#include "VuAudioDsp.h"

#include <algorithm>
#include <cmath>

#include "VUBallistics.h"
#include "VuMeterModel.h"

namespace {

float effectiveReferenceDbfs(const VuReferenceOptions& ref) {
    if (ref.referenceDbfsOverride) {
        return static_cast<float>(ref.referenceDbfs);
    }
    if (ref.deviceType == 1) {
        return -0.0f; // Microphone mode
    }
    return -14.0f; // System output mode
}

// Alvo do medidor limitado à escala física, com gate de repouso:
// ruído/sinal residual inaudível (até kRestMarginDb acima do batente)
// não pode segurar a agulha fora do repouso. Sinal real acima da
// margem passa e continua subindo normalmente.
float targetWithRestGate(float rawVu, float minVu, float maxVu) {
    constexpr float kRestMarginDb = 3.0f;
    if (rawVu < minVu + kRestMarginDb) {
        return minVu;
    }
    return std::clamp(rawVu, minVu, maxVu);
}

struct BlockTargets {
    float leftDb;
    float rightDb;
    bool wokeUp;
};

BlockTargets computeTargets(const float* data,
                            unsigned int frames,
                            unsigned int channels,
                            const VuReferenceOptions& ref,
                            VuAudioDspState& state,
                            float minVu,
                            float maxVu) {
    BlockTargets out{minVu, minVu, false};
    if (!data || frames == 0 || channels == 0)
        return out;

    const float refDbfs = effectiveReferenceDbfs(ref);
    const double voltsPerUnit = VuMeterModel::voltsPerUnitForReference(refDbfs);

    double currentL = 0.0;
    double currentR = 0.0;
    VuMeterModel::normalizedCurrentFromBlock(
        data, frames, channels, voltsPerUnit, currentL, currentR);

    const float rawL = static_cast<float>(VuMeterModel::levelDbFromNormalizedCurrent(currentL));
    const float rawR = static_cast<float>(VuMeterModel::levelDbFromNormalizedCurrent(currentR));

    out.leftDb = targetWithRestGate(rawL, minVu, maxVu);
    out.rightDb = targetWithRestGate(rawR, minVu, maxVu);

    constexpr float kAwakeMarginDb = 3.0f;
    if (!state.meterAwake &&
        (rawL > minVu + kAwakeMarginDb || rawR > minVu + kAwakeMarginDb)) {
        state.meterAwake = true;
        out.wokeUp = true;
    }
    return out;
}

} // namespace

void processInterleavedFloatAudioToVuDb(const float* data,
                                       unsigned int frames,
                                       unsigned int channels,
                                       float sampleRate,
                                       const VuReferenceOptions& ref,
                                       VUBallistics& ballisticsL,
                                       VUBallistics& ballisticsR,
                                       VuAudioDspState& state,
                                       float minVu,
                                       float maxVu,
                                       float& outVuL,
                                       float& outVuR) {
    if (!data || frames == 0 || channels == 0 || sampleRate <= 0.0f) {
        outVuL = minVu;
        outVuR = minVu;
        return;
    }

    const BlockTargets targets = computeTargets(data, frames, channels, ref, state, minVu, maxVu);
    const float targetL =
        static_cast<float>(VuMeterModel::normalizedCurrentForLevelDb(targets.leftDb));
    const float targetR =
        static_cast<float>(VuMeterModel::normalizedCurrentForLevelDb(targets.rightDb));

    float dt = static_cast<float>(frames) / sampleRate;
    dt = std::min(dt, 0.250f);

    float uL = 0.0f;
    float uR = 0.0f;
    if (targets.wokeUp) {
        ballisticsL.reset(targetL);
        ballisticsR.reset(targetR);
        uL = targetL;
        uR = targetR;
    } else {
        uL = ballisticsL.process(targetL, dt);
        uR = ballisticsR.process(targetR, dt);
    }

    outVuL = std::clamp(static_cast<float>(VuMeterModel::levelDbFromNormalizedCurrent(uL)), minVu, maxVu);
    outVuR = std::clamp(static_cast<float>(VuMeterModel::levelDbFromNormalizedCurrent(uR)), minVu, maxVu);
}

void processInterleavedFloatAudioInSlices(const float* data,
                                          unsigned int frames,
                                          unsigned int channels,
                                          float sampleRate,
                                          const VuReferenceOptions& ref,
                                          VUBallistics& ballisticsL,
                                          VUBallistics& ballisticsR,
                                          VuAudioDspState& state,
                                          float minVu,
                                          float maxVu,
                                          float& outVuL,
                                          float& outVuR) {
    if (!data || frames == 0 || channels == 0 || sampleRate <= 0.0f) {
        outVuL = minVu;
        outVuR = minVu;
        return;
    }

    const unsigned int framesPerSlice =
        std::max(1u, static_cast<unsigned int>(0.050f * sampleRate));

    float vuL = minVu;
    float vuR = minVu;

    for (unsigned int offset = 0; offset < frames; offset += framesPerSlice) {
        const unsigned int sliceFrames = std::min(framesPerSlice, frames - offset);
        processInterleavedFloatAudioToVuDb(data + static_cast<size_t>(offset) * channels,
                                           sliceFrames,
                                           channels,
                                           sampleRate,
                                           ref,
                                           ballisticsL,
                                           ballisticsR,
                                           state,
                                           minVu,
                                           maxVu,
                                           vuL,
                                           vuR);
    }

    outVuL = vuL;
    outVuR = vuR;
}

void processInterleavedFloatAudioToTargets(const float* data,
                                           unsigned int frames,
                                           unsigned int channels,
                                           float sampleRate,
                                           const VuReferenceOptions& ref,
                                           VuAudioDspState& state,
                                           float minVu,
                                           float maxVu,
                                           float& outTargetL,
                                           float& outTargetR,
                                           bool& outWokeUp) {
    (void)sampleRate;
    outTargetL = minVu;
    outTargetR = minVu;
    outWokeUp = false;
    if (!data || frames == 0 || channels == 0)
        return;

    const BlockTargets targets = computeTargets(data, frames, channels, ref, state, minVu, maxVu);
    outTargetL = targets.leftDb;
    outTargetR = targets.rightDb;
    outWokeUp = targets.wokeUp;
}

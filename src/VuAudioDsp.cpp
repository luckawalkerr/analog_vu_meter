#include "VuAudioDsp.h"

#include <algorithm>
#include <cmath>

#include "VuMeterModel.h"

namespace {

float effectiveReferenceDbfs(const VuReferenceOptions& ref) {
    if (ref.referenceDbfsOverride && std::isfinite(ref.referenceDbfs)) {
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

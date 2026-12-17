#include "VuAudioDsp.h"

#include <algorithm>
#include <cmath>

#include "VUBallistics.h"

namespace {

void computeBufferRms(const float* data, unsigned int frames, unsigned int channels, float* rmsL,
                      float* rmsR) {
    double sumL = 0.0;
    double sumR = 0.0;

    for (unsigned int i = 0; i < frames; ++i) {
        const float rawL = data[i * channels + 0];
        const float rawR = (channels > 1) ? data[i * channels + 1] : rawL;

        sumL += static_cast<double>(rawL) * static_cast<double>(rawL);
        sumR += static_cast<double>(rawR) * static_cast<double>(rawR);
    }

    *rmsL = std::sqrt(static_cast<float>(sumL / frames));
    *rmsR = std::sqrt(static_cast<float>(sumR / frames));
}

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

    // --- Compute raw RMS for this buffer ---
    float rmsL = 0.0f;
    float rmsR = 0.0f;
    computeBufferRms(data, frames, channels, &rmsL, &rmsR);

    // --- Integração Digital (Eletrônica do VU Meter) ---
    // O VU meter clássico tem uma resposta de integração de ~20ms para o RMS.
    const float vuTau = 0.020f;
    float dt = static_cast<float>(frames) / sampleRate;
    // Teto só como guarda de stall (servidor travou e entregou bloco
    // gigante). 250 ms fica acima de qualquer quantum real, então o dt
    // normal nunca é cortado: com o teto antigo de 50 ms, um bloco de
    // 85-340 ms avançava só 50 ms de física por bloco e a agulha andava
    // em câmera lenta.
    dt = std::min(dt, 0.250f);
    const float alpha = std::exp(-dt / vuTau);

    state.rmsL_smooth = alpha * state.rmsL_smooth + (1.0f - alpha) * (rmsL * rmsL);
    state.rmsR_smooth = alpha * state.rmsR_smooth + (1.0f - alpha) * (rmsR * rmsR);

    float rmsL_vu = std::sqrt(state.rmsL_smooth);
    float rmsR_vu = std::sqrt(state.rmsR_smooth);

    // --- Noise floor aplicado ao RMS suavizado ---
    const float noiseFloor = 0.001f; // ~ -60 dBFS
    if (rmsL_vu < noiseFloor) rmsL_vu = 0.0f;
    if (rmsR_vu < noiseFloor) rmsR_vu = 0.0f;

    // --- Convert to dBFS ---
    const float eps = 1e-12f;
    const float dbfsL = 20.0f * std::log10(std::max(rmsL_vu, eps));
    const float dbfsR = 20.0f * std::log10(std::max(rmsR_vu, eps));

    // --- Reference level for hi-fi VU behavior ---
    const float effectiveRefDbfs = effectiveReferenceDbfs(ref);

    // Limita o alvo à escala física do medidor (batente inferior e superior).
    // Sem isso, no silêncio absoluto o alvo vai para -240 dB, e a agulha
    // demora uma eternidade para subir quando o som volta.
    const float targetVuL = targetWithRestGate(dbfsL - effectiveRefDbfs, minVu, maxVu);
    const float targetVuR = targetWithRestGate(dbfsR - effectiveRefDbfs, minVu, maxVu);

    if (!state.meterAwake && (rmsL_vu > 0.002f || rmsR_vu > 0.002f)) {
        ballisticsL.reset(targetVuL);
        ballisticsR.reset(targetVuR);
        state.meterAwake = true;
    }

    // --- Aplica a física mecânica real (Massa-Mola-Amortecedor) ---
    float vuL = ballisticsL.process(targetVuL, dt, minVu);
    float vuR = ballisticsR.process(targetVuR, dt, minVu);

    // --- Clamp to meter scale ---
    vuL = std::clamp(vuL, minVu, maxVu);
    vuR = std::clamp(vuR, minVu, maxVu);

    outVuL = vuL;
    outVuR = vuR;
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

    // 50 ms = o teto que o DSP sempre teve. Bloco até esse tamanho não é
    // fatiado e passa por UMA chamada, idêntica à de antes (bit a bit).
    // Acima disso (quantum alto do PipeWire) fatia para o tempo simulado
    // não ficar menor que o tempo real.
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
    outTargetL = minVu;
    outTargetR = minVu;
    outWokeUp = false;
    if (!data || frames == 0 || channels == 0 || sampleRate <= 0.0f) {
        return;
    }

    const unsigned int framesPerSlice =
        std::max(1u, static_cast<unsigned int>(0.050f * sampleRate));
    const float vuTau = 0.020f;
    const float noiseFloor = 0.001f;
    const float eps = 1e-12f;
    const float effectiveRefDbfs = effectiveReferenceDbfs(ref);

    for (unsigned int offset = 0; offset < frames; offset += framesPerSlice) {
        const unsigned int sliceFrames = std::min(framesPerSlice, frames - offset);
        const float* slice = data + static_cast<size_t>(offset) * channels;

        float rmsL = 0.0f;
        float rmsR = 0.0f;
        computeBufferRms(slice, sliceFrames, channels, &rmsL, &rmsR);

        float dt = static_cast<float>(sliceFrames) / sampleRate;
        dt = std::min(dt, 0.250f);
        const float alpha = std::exp(-dt / vuTau);

        state.rmsL_smooth = alpha * state.rmsL_smooth + (1.0f - alpha) * (rmsL * rmsL);
        state.rmsR_smooth = alpha * state.rmsR_smooth + (1.0f - alpha) * (rmsR * rmsR);

        float rmsL_vu = std::sqrt(state.rmsL_smooth);
        float rmsR_vu = std::sqrt(state.rmsR_smooth);
        if (rmsL_vu < noiseFloor) rmsL_vu = 0.0f;
        if (rmsR_vu < noiseFloor) rmsR_vu = 0.0f;

        const float dbfsL = 20.0f * std::log10(std::max(rmsL_vu, eps));
        const float dbfsR = 20.0f * std::log10(std::max(rmsR_vu, eps));

        outTargetL = targetWithRestGate(dbfsL - effectiveRefDbfs, minVu, maxVu);
        outTargetR = targetWithRestGate(dbfsR - effectiveRefDbfs, minVu, maxVu);

        if (!state.meterAwake && (rmsL_vu > 0.002f || rmsR_vu > 0.002f)) {
            state.meterAwake = true;
            outWokeUp = true;
        }
    }
}

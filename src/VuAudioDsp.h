#pragma once

class VUBallistics;

struct VuReferenceOptions {
    double referenceDbfs = -14.0;
    bool referenceDbfsOverride = false;

    // 0 = system output, 1 = microphone
    int deviceType = 0;
};

struct VuAudioDspState {
    // Kept for backend state-copy compatibility (macOS copies these fields);
    // the physical model no longer uses the 20 ms RMS smoother.
    float rmsL_smooth = 0.0f;
    float rmsR_smooth = 0.0f;
    bool meterAwake = false;
};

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
                                       float& outVuR);

// Runs the DSP over a capture block, splitting it into pieces of at most
// 50 ms when the block is larger. A large PipeWire quantum delivers blocks of
// 85-340 ms; above the old 50 ms cap the 20 ms RMS integrator and the
// ballistics advanced only 50 ms of simulated time per block, so the needle
// moved in slow motion. Blocks up to 50 ms are NOT split: they take the same
// single call as before, bit for bit. Same model, same state across slices.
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
                                          float& outVuR);

// Calcula apenas o alvo do VU (retificador de óxido de cobre, média de
// corrente, nível VU equivalente e gate de repouso), sem rodar a mola.
// O thread de áudio publica esse alvo e a GUI integra a mola linear em
// corrente no seu próprio timer: a cadência visual fica independente do
// quantum/latência do PipeWire. outWokeUp é true quando o medidor acordou
// do repouso nesta chamada (a mola deve resetar para o alvo).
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
                                           bool& outWokeUp);
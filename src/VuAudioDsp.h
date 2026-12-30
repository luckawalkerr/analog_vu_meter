#pragma once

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
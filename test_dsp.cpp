#include "VUBallistics.h"
#include "VuAudioDsp.h"
#include "VuMeterModel.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

namespace {
int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

bool near(double a, double b, double eps) {
    return std::fabs(a - b) <= eps;
}

std::vector<float> makeSine(unsigned int frames,
                            unsigned int channels,
                            double levelVu,
                            double referenceDbfs,
                            double sampleRate = 48000.0,
                            double frequency = 1000.0) {
    std::vector<float> data(static_cast<size_t>(frames) * channels, 0.0f);
    // 0 VU sine has RMS = 10^(referenceDbfs / 20) in normalized full-scale units.
    const double peak = std::sqrt(2.0) * std::pow(10.0, referenceDbfs / 20.0) *
                        std::pow(10.0, levelVu / 20.0);
    for (unsigned int i = 0; i < frames; ++i) {
        const double phase = 2.0 * 3.14159265358979323846 * frequency *
                             static_cast<double>(i) / sampleRate;
        const float sample = static_cast<float>(peak * std::sin(phase));
        for (unsigned int c = 0; c < channels; ++c)
            data[static_cast<size_t>(i) * channels + c] = sample;
    }
    return data;
}

std::vector<float> makeSquare(unsigned int frames,
                              unsigned int channels,
                              double rmsVu,
                              double referenceDbfs,
                              double sampleRate = 48000.0,
                              double frequency = 1000.0) {
    std::vector<float> data(static_cast<size_t>(frames) * channels, 0.0f);
    // Same RMS as a sine at rmsVu, but lower peak: the rectifier must not
    // collapse this back to an RMS reading.
    const double amplitude = std::pow(10.0, referenceDbfs / 20.0) *
                             std::pow(10.0, rmsVu / 20.0);
    for (unsigned int i = 0; i < frames; ++i) {
        const double phase = 2.0 * 3.14159265358979323846 * frequency *
                             static_cast<double>(i) / sampleRate;
        const float sample = static_cast<float>(std::sin(phase) >= 0.0 ? amplitude : -amplitude);
        for (unsigned int c = 0; c < channels; ++c)
            data[static_cast<size_t>(i) * channels + c] = sample;
    }
    return data;
}

void checkDefaultReferences() {
    const float minVu = -20.0f;
    const float maxVu = 3.0f;
    const int deviceTypes[] = {0, 1};
    for (int deviceType : deviceTypes) {
        const double ref = deviceType == 1 ? 0.0 : -14.0;
        const std::vector<float> sine = makeSine(4800, 2, 0.0, ref);
        VuReferenceOptions options;
        options.deviceType = deviceType;
        options.referenceDbfsOverride = false;
        VuAudioDspState state;
        float outL = 0.0f;
        float outR = 0.0f;
        bool woke = false;
        processInterleavedFloatAudioToTargets(sine.data(), 4800, 2, 48000.0f, options, state,
                                              minVu, maxVu, outL, outR, woke);
        check(near(outL, 0.0, 0.05),
              deviceType == 1 ? "mic default reference is 0 dBFS" : "system default reference is -14 dBFS");
        check(near(outR, 0.0, 0.05), "default reference target R matches");
    }
    const std::vector<float> sine = makeSine(4800, 2, 0.0, -14.0);
    VuReferenceOptions options;
    options.referenceDbfsOverride = true;
    options.referenceDbfs = std::numeric_limits<double>::quiet_NaN();
    VuAudioDspState state;
    float outL = 0.0f;
    float outR = 0.0f;
    bool woke = false;
    processInterleavedFloatAudioToTargets(sine.data(), 4800, 2, 48000.0f, options, state,
                                          minVu, maxVu, outL, outR, woke);
    check(near(outL, 0.0, 0.05), "non-finite override falls back to system default");
}

} // namespace

int main() {
    checkDefaultReferences();
    // Physical rectifier table: 1.0 at 0 VU, p ~ 1.2 signature at the top.
    const double r0 = VuMeterModel::normalizedCurrentForLevelDb(0.0);
    const double r3 = VuMeterModel::normalizedCurrentForLevelDb(3.0);
    const double r20 = VuMeterModel::normalizedCurrentForLevelDb(-20.0);
    check(near(r0, 1.0, 1e-6), "r(0 VU) == 1");
    check(near(r3, 1.504, 0.01), "r(+3 VU) ~ 1.504 (p ~ 1.2)");
    check(near(r20, 0.054, 0.002), "r(-20 VU) ~ 0.054");
    for (double level : {-20.0, -10.0, -5.0, 0.0, 2.0, 3.0}) {
        const double u = VuMeterModel::normalizedCurrentForLevelDb(level);
        const double back = VuMeterModel::levelDbFromNormalizedCurrent(u);
        check(near(back, level, 0.02), "level <-> normalized current roundtrip");
    }

    // DSP target: sine at 0 VU, reference -14 dBFS, 100 ms block.
    const double ref = -14.0;
    const float minVu = -20.0f;
    const float maxVu = 3.0f;
    for (double level : {-10.0, 0.0, 2.5, 3.0}) {
        const std::vector<float> sine = makeSine(4800, 2, level, ref);
        VuReferenceOptions options;
        options.referenceDbfs = ref;
        options.referenceDbfsOverride = true;
        VuAudioDspState state;
        float outL = 0.0f;
        float outR = 0.0f;
        bool woke = false;
        processInterleavedFloatAudioToTargets(sine.data(), 4800, 2, 48000.0f, options, state,
                                              minVu, maxVu, outL, outR, woke);
        check(near(outL, level, 0.05), "sine block target L matches input VU");
        check(near(outR, level, 0.05), "sine block target R matches input VU");
        check(woke, "signal above rest gate wakes meter");
    }

    // Same-RMS square wave has a different rectified-current average than a
    // sine, so the physical movement reads it above 0 VU (about +0.73 VU).
    {
        const std::vector<float> square = makeSquare(4800, 2, 0.0, ref);
        VuReferenceOptions options;
        options.referenceDbfs = ref;
        options.referenceDbfsOverride = true;
        VuAudioDspState state;
        float outL = 0.0f;
        float outR = 0.0f;
        bool woke = false;
        processInterleavedFloatAudioToTargets(square.data(), 4800, 2, 48000.0f, options, state,
                                              minVu, maxVu, outL, outR, woke);
        std::printf("square wave 0 VU RMS: %.4f VU\n", outL);
        check(near(outL, 0.73, 0.03), "square wave at 0 VU RMS reads differently from sine");
        check(near(outR, outL, 1e-4), "square wave L/R agree");
        check(woke, "square wave wakes meter");
    }

    // Silence falls to the rest floor.
    {
        std::vector<float> silence(4800 * 2, 0.0f);
        VuReferenceOptions options;
        options.referenceDbfs = ref;
        options.referenceDbfsOverride = true;
        VuAudioDspState state;
        float outL = 0.0f;
        float outR = 0.0f;
        bool woke = false;
        processInterleavedFloatAudioToTargets(silence.data(), 4800, 2, 48000.0f, options, state,
                                              minVu, maxVu, outL, outR, woke);
        check(near(outL, minVu, 1e-4), "silence target L floors at minVu");
        check(near(outR, minVu, 1e-4), "silence target R floors at minVu");
    }

    // ANSI movement: linear second-order step in normalized current.
    {
        VUBallistics b;
        b.reset(0.0f);
        const double dt = 0.001;
        double t = 0.0;
        double t99 = -1.0;
        double peak = 0.0;
        for (int i = 0; i < 1000; ++i) {
            t += dt;
            const float value = b.process(1.0f, static_cast<float>(dt));
            peak = std::max(peak, static_cast<double>(value));
            if (t99 < 0.0 && value >= 0.99f)
                t99 = t;
        }
        const double overshoot = (peak - 1.0) * 100.0;
        check(t99 >= 0.27 && t99 <= 0.33, "t99 within 300 ms +/- 10%");
        check(overshoot >= 1.0 && overshoot <= 1.5, "overshoot within 1.0-1.5%");
        std::printf("ballistics: t99=%.1f ms overshoot=%.2f%%\n", t99 * 1000.0, overshoot);
    }

    // Symmetric response: rising and falling steps use the same movement.
    {
        VUBallistics rise;
        VUBallistics fall;
        rise.reset(0.0f);
        fall.reset(1.0f);
        const float dt = 0.005f;
        for (int i = 0; i < 200; ++i) {
            rise.process(1.0f, dt);
            fall.process(0.0f, dt);
        }
        const float r = rise.process(1.0f, dt);
        const float f = fall.process(0.0f, dt);
        check(near(1.0 + (r - 1.0), 1.0 - f, 0.02), "rise/fall symmetric in current domain");
    }

    std::printf(failures == 0 ? "test_dsp OK\n" : "test_dsp FAILED\n");
    return failures == 0 ? 0 : 1;
}

#if defined(__linux__)

#include "AudioCapture.h"
#include "VuAudioDsp.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include <QByteArray>
#include <QDebug>
#include <QPair>
#include <QTimer>
#include <pulse/pulseaudio.h>

namespace {

// The stream is opened with the device's native sample spec so PulseAudio
// never has to insert a converter for our capture. That converter used to
// reconfigure the sink graph on attach and cut the phase of whatever was
// playing. The DSP stays float-only: convert here instead.
bool isSupportedCaptureFormat(pa_sample_format_t format) {
    switch (format) {
    case PA_SAMPLE_FLOAT32LE:
    case PA_SAMPLE_S32LE:
    case PA_SAMPLE_S24LE:
    case PA_SAMPLE_S16LE:
        return true;
    default:
        return false;
    }
}

void convertCaptureToFloat(pa_sample_format_t format, const void* src, float* dst, size_t samples) {
    switch (format) {
    case PA_SAMPLE_FLOAT32LE:
        std::memcpy(dst, src, samples * sizeof(float));
        break;
    case PA_SAMPLE_S32LE: {
        const auto* in = static_cast<const uint8_t*>(src);
        for (size_t i = 0; i < samples; ++i) {
            int32_t v = 0;
            std::memcpy(&v, in + i * sizeof(v), sizeof(v));
            dst[i] = static_cast<float>(v) / 2147483648.0f;
        }
        break;
    }
    case PA_SAMPLE_S24LE: {
        const auto* in = static_cast<const uint8_t*>(src);
        for (size_t i = 0; i < samples; ++i) {
            int32_t v = static_cast<int32_t>(in[i * 3]) | (static_cast<int32_t>(in[i * 3 + 1]) << 8)
                        | (static_cast<int32_t>(in[i * 3 + 2]) << 16);
            if (v & 0x800000) {
                v -= 0x1000000; // sign-extend 24 -> 32 bits
            }
            dst[i] = static_cast<float>(v) / 8388608.0f;
        }
        break;
    }
    case PA_SAMPLE_S16LE: {
        const auto* in = static_cast<const uint8_t*>(src);
        for (size_t i = 0; i < samples; ++i) {
            int16_t v = 0;
            std::memcpy(&v, in + i * sizeof(v), sizeof(v));
            dst[i] = static_cast<float>(v) / 32768.0f;
        }
        break;
    }
    default:
        break;
    }
}

struct EnumerateSourceContext {
    QList<AudioCapture::DeviceInfo>* result;
    QString defaultName;
};

struct SinkListContext {
    QString* out;
    QString defaultName;
};

struct SourceListContext {
    QString* out;
    QString defaultName;
};

void paReadyFlagCallback(pa_context* c, void* userdata) {
    auto* flag = static_cast<bool*>(userdata);
    pa_context_state_t st = pa_context_get_state(c);
    if (st == PA_CONTEXT_READY || st == PA_CONTEXT_FAILED || st == PA_CONTEXT_TERMINATED)
        *flag = true;
}

void enumerateSourceCallback(pa_context*, const pa_source_info* info, int eol, void* userdata) {
    if (eol > 0 || !info)
        return;

    auto* ctx = static_cast<EnumerateSourceContext*>(userdata);

    AudioCapture::DeviceInfo device;
    device.name = QString::fromUtf8(info->description);
    device.uid = QString::fromUtf8(info->name);
    device.channels = static_cast<int>(info->sample_spec.channels);
    device.isInput = true;
    device.isDefault = (QString::fromUtf8(info->name) == ctx->defaultName);

    ctx->result->append(device);
}

void sinkListCallback(pa_context*, const pa_sink_info* info, int eol, void* userdata) {
    if (eol > 0 || !info)
        return;

    auto* ctx = static_cast<SinkListContext*>(userdata);

    bool isDefault = (QString::fromUtf8(info->name) == ctx->defaultName);

    ctx->out->append(
        QString("Sink: %1%2\n").arg(QString::fromUtf8(info->name)).arg(isDefault ? "   [DEFAULT]" : ""));
    ctx->out->append(QString("  Description: %1\n").arg(QString::fromUtf8(info->description)));
    ctx->out->append(QString("  Monitor source: %1\n\n").arg(QString::fromUtf8(info->monitor_source_name)));
}

void sourceListCallback(pa_context*, const pa_source_info* info, int eol, void* userdata) {
    if (eol > 0 || !info)
        return;

    auto* ctx = static_cast<SourceListContext*>(userdata);

    bool isDefault = (QString::fromUtf8(info->name) == ctx->defaultName);

    ctx->out->append(
        QString("Source: %1%2\n").arg(QString::fromUtf8(info->name)).arg(isDefault ? "   [DEFAULT]" : ""));
    ctx->out->append(QString("  Description: %1\n\n").arg(QString::fromUtf8(info->description)));
}

bool waitForPaContextReady(pa_mainloop* ml, pa_context* ctx) {
    bool ready = false;

    pa_context_set_state_callback(ctx, &paReadyFlagCallback, &ready);
    if (pa_context_connect(ctx, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0) {
        pa_context_set_state_callback(ctx, nullptr, nullptr);
        return false;
    }

    while (!ready) {
        int ret = 0;
        if (pa_mainloop_iterate(ml, 1, &ret) < 0)
            break;
    }

    // 'ready' lives on this frame: the callback must not outlive it. Clearing
    // also keeps the context free of callbacks that the callers never read.
    pa_context_set_state_callback(ctx, nullptr, nullptr);

    return pa_context_get_state(ctx) == PA_CONTEXT_READY;
}

void runPaOperation(pa_mainloop* ml, pa_operation* op) {
    if (!op)
        return;
    while (pa_operation_get_state(op) == PA_OPERATION_RUNNING) {
        int ret = 0;
        if (pa_mainloop_iterate(ml, 1, &ret) < 0)
            break;
    }
    pa_operation_unref(op);
}

// Idle watchdog tick: 50 ms keeps the simulated fall at real-time speed
// (the DSP caps dt at 50 ms per call).
constexpr int kIdleTickMs = 50;

qint64 monotonicMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Deadline for the idle watchdog on the rttime clock (monotonic), in usec.
pa_usec_t nextIdleTickRt() {
    return pa_rtclock_now() + static_cast<pa_usec_t>(kIdleTickMs) * 1000;
}

} // namespace

constexpr int kStreamSetupTimeoutMs = 2000;

AudioCapture::AudioCapture(const Options& options, QObject* parent)
    : QObject(parent), options_(options), currentDeviceUID_(options.deviceName) {
    const bool refValid = std::isfinite(options_.referenceDbfs);
    refDbfs_.store(refValid ? options_.referenceDbfs : -14.0, std::memory_order_relaxed);
    refDbfsOverride_.store(refValid && options_.referenceDbfsOverride, std::memory_order_relaxed);
    deviceType_.store(options_.deviceType, std::memory_order_relaxed);

    switchTimer_ = new QTimer(this);
    switchTimer_->setInterval(10);
    connect(switchTimer_, &QTimer::timeout, this, &AudioCapture::pollDeviceSwitch);
}

AudioCapture::~AudioCapture() { stop(); }

bool AudioCapture::start(QString* errorOut) {
    if (running_.exchange(true)) {
        return true;
    }

    // Initialize PulseAudio mainloop and context
    mainloop_ = pa_mainloop_new();
    if (!mainloop_) {
        if (errorOut) {
            *errorOut = QStringLiteral("Failed to create PulseAudio mainloop");
        }
        running_.store(false, std::memory_order_relaxed);
        return false;
    }

    context_ = pa_context_new(pa_mainloop_get_api(mainloop_), "Analog VU Meter");
    if (!context_) {
        if (errorOut) {
            *errorOut = QStringLiteral("Failed to create PulseAudio context");
        }
        pa_mainloop_free(mainloop_);
        mainloop_ = nullptr;
        running_.store(false, std::memory_order_relaxed);
        return false;
    }

    pa_context_set_state_callback(context_, &AudioCapture::context_state_callback, this);

    int connect_result = pa_context_connect(context_, nullptr, PA_CONTEXT_NOFLAGS, nullptr);
    if (connect_result < 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("Failed to connect to PulseAudio: %1").arg(pa_strerror(connect_result));
        }
        pa_context_unref(context_);
        context_ = nullptr;
        pa_mainloop_free(mainloop_);
        mainloop_ = nullptr;
        running_.store(false, std::memory_order_relaxed);
        return false;
    }

    // Start the PulseAudio mainloop in a separate thread. All mainloop access
    // happens on that thread; stop() only flips running_ and wakes the poll.
    // The bounded poll timeout avoids a lost wakeup leaving join() hung.
    streamState_.store(0, std::memory_order_relaxed);
    thread_ = std::thread([this]() {
        while (running_.load(std::memory_order_acquire)) {
            if (pa_mainloop_prepare(mainloop_, 50000) < 0)
                break;
            if (pa_mainloop_poll(mainloop_) < 0)
                break;
            if (pa_mainloop_dispatch(mainloop_) < 0)
                break;
        }
    });

    if (errorOut) {
        *errorOut = QString();
    }
    return true;
}

void AudioCapture::stop() {
    if (switchTimer_)
        switchTimer_->stop();
    switchInProgress_ = false;
    pendingSwitchUid_.clear();
    if (!running_.exchange(false)) {
        return;
    }

    if (mainloop_) {
        pa_mainloop_wakeup(mainloop_);
    }

    if (thread_.joinable()) {
        thread_.join();
    }

    // Mainloop thread is done: no more timer dispatches, safe to free.
    disarmIdleWatchdog();

    if (stream_) {
        pa_stream_disconnect(stream_);
        pa_stream_unref(stream_);
        stream_ = nullptr;
    }
    if (context_) {
        pa_context_disconnect(context_);
        pa_context_unref(context_);
        context_ = nullptr;
    }
    if (mainloop_) {
        pa_mainloop_free(mainloop_);
        mainloop_ = nullptr;
    }
    streamState_.store(0, std::memory_order_relaxed);
}

void AudioCapture::disarmIdleWatchdog() {
    if (!idleEvent_) {
        return;
    }
    if (mainloop_) {
        pa_mainloop_get_api(mainloop_)->time_free(idleEvent_);
    }
    idleEvent_ = nullptr;
}

void AudioCapture::armIdleWatchdog() {
    if (idleEvent_ || !context_) {
        return;
    }
    if (qEnvironmentVariableIsSet("VU_DEBUG")) {
        qDebug() << "VU: stream READY, idle watchdog armed";
    }
    lastCallbackMs_.store(monotonicMs(), std::memory_order_relaxed);

    // rttime expects the mainloop monotonic clock (pa_rtclock_now). Wall-clock
    // values (pa_gettimeofday) schedule the event in the far future, so it
    // never fires and a suspended sink leaves the needle frozen mid-scale.
    idleEvent_ = pa_context_rttime_new(context_, nextIdleTickRt(), &AudioCapture::idle_timeout_callback, this);
}

void AudioCapture::idle_timeout_callback(pa_mainloop_api* api, pa_time_event* e, const struct timeval* tv,
                                         void* userdata) {
    (void)api;
    (void)tv;
    auto* self = static_cast<AudioCapture*>(userdata);

    // Rearm first: one-shot source that keeps ticking for the session.
    pa_context_rttime_restart(self->context_, e, nextIdleTickRt());

    if (!self->running_.load(std::memory_order_relaxed)) {
        return;
    }
    if (self->streamState_.load(std::memory_order_acquire) != 1 || !self->stream_) {
        return;
    }

    // Dispositivo RUNNING = áudio vivo, mesmo que chegue em rajadas
    // (quantum grande). O read callback é quem manda na agulha.
    if (self->targetRunning_.load(std::memory_order_relaxed)) {
        return;
    }

    // Data still flowing: the read callback owns the needle.
    const qint64 now = monotonicMs();
    if (now - self->lastCallbackMs_.load(std::memory_order_relaxed) < kIdleTickMs) {
        return;
    }

    const pa_sample_spec* ss = pa_stream_get_sample_spec(self->stream_);
    if (!ss || ss->channels < 1 || ss->rate < 1) {
        return;
    }

    // Stream went idle (sink suspended with no playback): feed silence
    // through the normal DSP path so the target falls to the batente and
    // the GUI spring keeps animating down instead of freezing mid-fall.
    const unsigned int channels = ss->channels;
    const unsigned int frames = ss->rate / (1000 / kIdleTickMs);
    self->silenceBuffer_.assign(static_cast<size_t>(frames) * channels, 0.0f);

    VuReferenceOptions ref;
    ref.referenceDbfs = self->refDbfs_.load(std::memory_order_relaxed);
    ref.referenceDbfsOverride = self->refDbfsOverride_.load(std::memory_order_relaxed);
    ref.deviceType = self->deviceType_.load(std::memory_order_relaxed);

    const float floorVu = self->minVu_.load(std::memory_order_relaxed);
    float targetL = floorVu;
    float targetR = floorVu;
    bool wokeUp = false;
    processInterleavedFloatAudioToTargets(self->silenceBuffer_.data(),
                                          frames,
                                          channels,
                                          static_cast<float>(ss->rate),
                                          ref,
                                          self->dspState_,
                                          floorVu,
                                          self->maxVu_.load(std::memory_order_relaxed),
                                          targetL,
                                          targetR,
                                          wokeUp);

    self->targetLeftVuDb_.store(targetL, std::memory_order_relaxed);
    self->targetRightVuDb_.store(targetR, std::memory_order_relaxed);
    if (wokeUp)
        self->vuResetRequested_.store(true, std::memory_order_release);

    if (qEnvironmentVariableIsSet("VU_DEBUG")) {
        qDebug() << "VU idle watchdog: silence fed, targetL =" << targetL << "floor" << floorVu;
    }
}

void AudioCapture::pollDeviceSwitch() {
    if (!switchInProgress_)
        return;
    const int state = streamState_.load(std::memory_order_acquire);
    if (state == 0)
        return;

    QString error;
    if (state != 1) {
        std::lock_guard<std::mutex> lock(errorMutex_);
        error = lastErrorMessage_;
        if (error.isEmpty())
            error = QStringLiteral("Failed to start PulseAudio stream");
    }
    const QString uid = pendingSwitchUid_;
    if (state == 1) {
        switchTimer_->stop();
        switchInProgress_ = false;
        pendingSwitchUid_.clear();
        currentDeviceUID_ = uid;
        emit deviceChanged(uid);
        emit deviceSwitchFinished(uid, true, QString());
        return;
    }
    stop();
    finishDeviceSwitch(uid, false, error);
}

void AudioCapture::finishDeviceSwitch(const QString& deviceUID, bool ok, const QString& error) {
    emit deviceSwitchFinished(deviceUID, ok, error);
}

bool AudioCapture::switchDevice(const QString& deviceUID, QString* errorOut) {
    // Stop current capture
    stop();

    // Reset target to the active skin's floor; the GUI resets its spring.
    const float floorVu = minVu_.load(std::memory_order_relaxed);
    targetLeftVuDb_.store(floorVu, std::memory_order_relaxed);
    targetRightVuDb_.store(floorVu, std::memory_order_relaxed);
    vuResetRequested_.store(true, std::memory_order_release);

    // NEW: reset DSP state (era o motivo do click na troca)
    dspState_ = VuAudioDspState{};
    floatBuffer_.clear();

    // Update options with new device. Entries come from the source list:
    // names ending in ".monitor" are sink monitors (system output),
    // anything else is a live input such as a microphone. The type drives
    // DSP calibration; the capture lookup itself always uses the source.
    options_.deviceName = deviceUID;
    options_.deviceType = deviceUID.endsWith(QLatin1String(".monitor")) ? 0 : 1;
    deviceType_.store(options_.deviceType, std::memory_order_relaxed);

    if (!start(errorOut))
        return false;

    // Stream setup runs asynchronously on the PA thread. Return immediately;
    // the GUI is notified through deviceSwitchFinished() on READY/FAILED or
    // timeout, without blocking the event loop.
    pendingSwitchUid_ = deviceUID;
    switchInProgress_ = true;
    switchTimer_->start();
    QTimer::singleShot(kStreamSetupTimeoutMs, this, [this, deviceUID]() {
        if (!switchInProgress_ || pendingSwitchUid_ != deviceUID)
            return;
        switchTimer_->stop();
        switchInProgress_ = false;
        pendingSwitchUid_.clear();
        stop();
        finishDeviceSwitch(deviceUID, false, QStringLiteral("Timed out waiting for PulseAudio stream"));
    });
    return true;
}

QString AudioCapture::currentDeviceUID() const { return currentDeviceUID_; }

double AudioCapture::referenceDbfs() const { return refDbfs_.load(std::memory_order_relaxed); }

void AudioCapture::setReferenceDbfs(double value) {
    if (!std::isfinite(value))
        return;
    refDbfs_.store(value, std::memory_order_relaxed);
    refDbfsOverride_.store(true, std::memory_order_relaxed);
    options_.referenceDbfs = value;
    options_.referenceDbfsOverride = true;
}

void AudioCapture::setVuRange(float minVu, float maxVu) {
    // Guard against a malformed skin (MinLevel >= MaxLevel) or non-finite
    // limits: std::clamp with lo > hi or NaN is undefined. Keep previous range.
    if (!std::isfinite(minVu) || !std::isfinite(maxVu) || !(minVu < maxVu))
        return;
    minVu_.store(minVu, std::memory_order_relaxed);
    maxVu_.store(maxVu, std::memory_order_relaxed);
}

void AudioCapture::setBallisticsMobility(float mobilityPos, float mobilityNeg) {
    if (!std::isfinite(mobilityPos) || !std::isfinite(mobilityNeg))
        return;
    mobilityPos_.store(mobilityPos, std::memory_order_relaxed);
    mobilityNeg_.store(mobilityNeg, std::memory_order_relaxed);
}

float AudioCapture::targetLeftVuDb() const { return targetLeftVuDb_.load(std::memory_order_relaxed); }

float AudioCapture::targetRightVuDb() const { return targetRightVuDb_.load(std::memory_order_relaxed); }

bool AudioCapture::consumeVuReset() {
    return vuResetRequested_.exchange(false, std::memory_order_acq_rel);
}

float AudioCapture::minVu() const { return minVu_.load(std::memory_order_relaxed); }

float AudioCapture::maxVu() const { return maxVu_.load(std::memory_order_relaxed); }

float AudioCapture::ballisticsMobilityPos() const { return mobilityPos_.load(std::memory_order_relaxed); }

float AudioCapture::ballisticsMobilityNeg() const { return mobilityNeg_.load(std::memory_order_relaxed); }

QList<AudioCapture::DeviceInfo> AudioCapture::enumerateInputDevices() {
    QList<DeviceInfo> result;

    // Temporary mainloop + context for enumeration
    pa_mainloop* ml = pa_mainloop_new();
    if (!ml)
        return result;

    pa_context* ctx = pa_context_new(pa_mainloop_get_api(ml), "VU Meter Device List");
    if (!ctx) {
        pa_mainloop_free(ml);
        return result;
    }

    if (!waitForPaContextReady(ml, ctx)) {
        pa_context_disconnect(ctx);
        pa_context_unref(ctx);
        pa_mainloop_free(ml);
        return result;
    }

    // Get default source
    QString defaultSource;
    auto server_cb = [](pa_context*, const pa_server_info* info, void* userdata) {
        if (!info)
            return;
        auto* defSource = static_cast<QString*>(userdata);
        if (info->default_source_name)
            *defSource = QString::fromUtf8(info->default_source_name);
    };

    runPaOperation(ml, pa_context_get_server_info(ctx, server_cb, &defaultSource));

    // Enumerate sources
    EnumerateSourceContext sourceCtx{&result, defaultSource};
    runPaOperation(ml, pa_context_get_source_info_list(ctx, &enumerateSourceCallback, &sourceCtx));

    // Cleanup
    pa_context_disconnect(ctx);
    pa_context_unref(ctx);
    pa_mainloop_free(ml);

    return result;
}

QString AudioCapture::listDevicesString() {
    QString out;
    out += "PulseAudio devices:\n\n";

    // Temporary mainloop + context for enumeration
    pa_mainloop* ml = pa_mainloop_new();
    if (!ml)
        return "Failed to create PulseAudio mainloop\n";

    pa_context* ctx = pa_context_new(pa_mainloop_get_api(ml), "VU Meter Device List");
    if (!ctx) {
        pa_mainloop_free(ml);
        return "Failed to create PulseAudio context\n";
    }

    if (!waitForPaContextReady(ml, ctx)) {
        pa_context_disconnect(ctx);
        pa_context_unref(ctx);
        pa_mainloop_free(ml);
        return "PulseAudio context failed\n";
    }

    // --- Get default sink/source ---
    QString defaultSink;
    QString defaultSource;

    auto server_cb = [](pa_context*, const pa_server_info* info, void* userdata) {
        if (!info)
            return;
        auto* pair = static_cast<QPair<QString, QString>*>(userdata);
        if (info->default_sink_name)
            pair->first = QString::fromUtf8(info->default_sink_name);
        if (info->default_source_name)
            pair->second = QString::fromUtf8(info->default_source_name);
    };

    QPair<QString, QString> defaults;
    runPaOperation(ml, pa_context_get_server_info(ctx, server_cb, &defaults));

    defaultSink = defaults.first;
    defaultSource = defaults.second;

    // --- Enumerate sinks ---
    QString sinks;
    SinkListContext sinkCtx{&sinks, defaultSink};
    runPaOperation(ml, pa_context_get_sink_info_list(ctx, &sinkListCallback, &sinkCtx));

    // --- Enumerate sources ---
    QString sources;
    SourceListContext sourceCtx{&sources, defaultSource};
    runPaOperation(ml, pa_context_get_source_info_list(ctx, &sourceListCallback, &sourceCtx));

    // Cleanup
    pa_context_disconnect(ctx);
    pa_context_unref(ctx);
    pa_mainloop_free(ml);

    // --- Format output ---
    out += "=== Output Sinks ===\n";
    out += sinks;
    out += "=== Input Sources ===\n";
    out += sources;

    out += "\nUsage:\n";
    out += "  --device-type 0   Use system output (sink monitor)\n";
    out += "  --device-type 1   Use microphone input (source)\n";
    out += "  --device-name <name>   Use specific sink or source\n";

    return out;
}

// -------- PulseAudio callbacks --------

void AudioCapture::stream_read_callback(pa_stream* s, size_t length, void* userdata) {
    auto* self = static_cast<AudioCapture*>(userdata);
    const void* p = nullptr;

 if (pa_stream_peek(s, &p, &length) < 0) {
    return;
 }
 if (!p) {                    // hole: precisa consumir
    pa_stream_drop(s);
    return;
 }
 if (length == 0) {
    pa_stream_drop(s);
    return;
 }

    const pa_sample_spec* ss = pa_stream_get_sample_spec(s);
    if (!ss || ss->channels < 1) {
        pa_stream_drop(s);
        return;
    }

    if (!isSupportedCaptureFormat(ss->format)) {
        const QString message =
            QStringLiteral("Unsupported capture sample format: %1")
                .arg(QString::fromUtf8(pa_sample_format_to_string(ss->format)));
        self->setStreamError(message);
        self->streamState_.store(2, std::memory_order_release);
        emit self->errorOccurred(message);
        // Teardown from the caller thread would join this one; disconnect
        // the stream here instead and let stop() finish the cleanup.
        pa_stream_disconnect(s);
        return;
    }

    const unsigned int channels = ss->channels;
    const size_t sampleCount = length / pa_sample_size(ss);
    const unsigned int frames = static_cast<unsigned int>(sampleCount / channels);
    if (frames == 0) {
        pa_stream_drop(s);
        return;
    }
    self->lastCallbackMs_.store(monotonicMs(), std::memory_order_relaxed);

    if (qEnvironmentVariableIsSet("VU_DEBUG")) {
        static int readCount = 0;
        if (++readCount % 100 == 1) {
            qDebug() << "VU: read callback, count" << readCount;
        }
    }

    // Read callbacks for a stream all run on the PulseAudio mainloop thread,
    // so one buffer is enough.
    self->floatBuffer_.resize(sampleCount);
    convertCaptureToFloat(ss->format, p, self->floatBuffer_.data(), sampleCount);
    const float* data = self->floatBuffer_.data();

    VuReferenceOptions ref;
    ref.referenceDbfs = self->refDbfs_.load(std::memory_order_relaxed);
    ref.referenceDbfsOverride = self->refDbfsOverride_.load(std::memory_order_relaxed);
    ref.deviceType = self->deviceType_.load(std::memory_order_relaxed);

    const float floorVu = self->minVu_.load(std::memory_order_relaxed);
    float targetL = floorVu;
    float targetR = floorVu;
    bool wokeUp = false;
    processInterleavedFloatAudioToTargets(data,
                                          frames,
                                          channels,
                                          static_cast<float>(ss->rate),
                                          ref,
                                          self->dspState_,
                                          floorVu,
                                          self->maxVu_.load(std::memory_order_relaxed),
                                          targetL,
                                          targetR,
                                          wokeUp);

    if (qEnvironmentVariableIsSet("VU_DEBUG")) {
        static int dbgCount = 0;
        if (++dbgCount % 100 == 1) {
            qDebug() << "VU target out:" << targetL << targetR << "frames" << frames << "ch" << channels
                     << "rate" << ss->rate;
        }
    }

    self->targetLeftVuDb_.store(targetL, std::memory_order_relaxed);
    self->targetRightVuDb_.store(targetR, std::memory_order_relaxed);
    if (wokeUp)
        self->vuResetRequested_.store(true, std::memory_order_release);
    self->vuChanged_.store(true, std::memory_order_relaxed);

    pa_stream_drop(s);
}

void AudioCapture::stream_state_callback(pa_stream* s, void* userdata) {
    auto* self = static_cast<AudioCapture*>(userdata);

    switch (pa_stream_get_state(s)) {
    case PA_STREAM_READY: {
        self->streamState_.store(1, std::memory_order_release);
        self->armIdleWatchdog();
        break;
    }
    case PA_STREAM_FAILED: {
        const QString message = QStringLiteral("PulseAudio stream failed");
        self->setStreamError(message);
        self->streamState_.store(2, std::memory_order_release);
        emit self->errorOccurred(message);
        break;
    }
    default:
        break;
    }
}

void AudioCapture::sink_info_callback(pa_context* c, const pa_sink_info* si, int is_last, void* userdata) {
    (void)c;
    auto* self = static_cast<AudioCapture*>(userdata);

    // Final call of the operation carries a NULL info and is_last = 1.
    // That is completion, not an error.
    if (is_last > 0) {
        return;
    }
    if (is_last < 0 || !si) {
        const QString message = QStringLiteral("Failed to get sink info");
        self->setStreamError(message);
        self->streamState_.store(2, std::memory_order_release);
        emit self->errorOccurred(message);
        return;
    }

    // One target device, one stream. Ignore any extra sink info callbacks.
    if (self->stream_) {
        return;
    }

    self->targetIndex_ = si->index;
    self->targetIsSink_ = true;
    self->targetRunning_.store(si->state == PA_SINK_RUNNING, std::memory_order_relaxed);

    // Native sample spec: asking for float32 on an s32le monitor makes the
    // server insert a converter, and that reconfiguration can cut the phase
    // of audio already playing (audible click). stream_read_callback converts.
    pa_sample_spec nss = si->sample_spec; (void)nss;

    self->stream_ = pa_stream_new(self->context_, "VU Meter Capture", &nss, &si->channel_map);

    if (!self->stream_) {
        const QString message = QStringLiteral("Failed to create PulseAudio stream");
        self->setStreamError(message);
        self->streamState_.store(2, std::memory_order_release);
        emit self->errorOccurred(message);
        return;
    }
    pa_stream_set_state_callback(self->stream_, &AudioCapture::stream_state_callback, self);
    pa_stream_set_read_callback(self->stream_, &AudioCapture::stream_read_callback, self);

    pa_buffer_attr attr;
    
    attr.tlength   = (uint32_t)-1;
    attr.prebuf    = (uint32_t)-1;
    attr.minreq    = (uint32_t)-1; 
    // ~100 ms. Requesting a small fragment makes the server shrink the
    // device quantum, and that reconfiguration cuts the phase of anything
    // already playing (audible click). Small requests clicked in tests;
    // this size did not.
    attr.fragsize = 1024 * pa_sample_size(&si->sample_spec);
    // -1: o servidor escolhe. Teto fixo (8192 * pa_sample_size = 4096
    // frames em float32 estéreo) fica menor que um quantum grande (8192
    // frames) e o anel de captura estoura: o PipeWire descarta a maior
    // parte do áudio e entrega só uma fração por quantum (agulha lenta).
    attr.maxlength = (uint32_t)-1;

    if (pa_stream_connect_record(self->stream_, si->monitor_source_name, &attr, PA_STREAM_NOFLAGS) < 0) {
        const QString message = QStringLiteral("Failed to connect to sink monitor");
        self->setStreamError(message);
        self->streamState_.store(2, std::memory_order_release);
        emit self->errorOccurred(message);
    }
}

void AudioCapture::source_info_callback(pa_context* c, const pa_source_info* si, int is_last, void* userdata) {
    (void)c;
    auto* self = static_cast<AudioCapture*>(userdata);

    // Final call of the operation carries a NULL info and is_last = 1.
    // That is completion, not an error.
    if (is_last > 0) {
        return;
    }
    if (is_last < 0 || !si) {
        const QString message = QStringLiteral("Failed to get source info");
        self->setStreamError(message);
        self->streamState_.store(2, std::memory_order_release);
        emit self->errorOccurred(message);
        return;
    }

    // One target device, one stream. Ignore any extra source info callbacks.
    if (self->stream_) {
        return;
    }

    self->targetIndex_ = si->index;
    self->targetIsSink_ = false;
    self->targetRunning_.store(si->state == PA_SOURCE_RUNNING, std::memory_order_relaxed);

    // Same as the sink path: keep the native spec (a mic usually reports
    // s16le/s32le) and let stream_read_callback convert to float.
    pa_sample_spec nss = si->sample_spec; (void)nss;

    self->stream_ = pa_stream_new(self->context_, "VU Meter Capture", &nss, &si->channel_map);

    if (!self->stream_) {
        const QString message = QStringLiteral("Failed to create PulseAudio stream");
        self->setStreamError(message);
        self->streamState_.store(2, std::memory_order_release);
        emit self->errorOccurred(message);
        return;
    }
    pa_stream_set_state_callback(self->stream_, &AudioCapture::stream_state_callback, self);
    pa_stream_set_read_callback(self->stream_, &AudioCapture::stream_read_callback, self);

    pa_buffer_attr attr;
    attr.maxlength = (uint32_t)-1; // servidor escolhe (ver comentário no sink)
    attr.tlength = (uint32_t)-1;
    attr.prebuf = (uint32_t)-1;
    attr.minreq = (uint32_t)-1;
    attr.fragsize = 1024 * pa_sample_size(&si->sample_spec);
    // device quantum, and that reconfiguration cuts the phase of anything
    // already playing (audible click). This size was verified to not click.

    if (pa_stream_connect_record(self->stream_, si->name, &attr, PA_STREAM_NOFLAGS) < 0) {
        const QString message = QStringLiteral("Failed to connect to source");
        self->setStreamError(message);
        self->streamState_.store(2, std::memory_order_release);
        emit self->errorOccurred(message);
    }
}

void AudioCapture::server_info_callback(pa_context* c, const pa_server_info* info, void* userdata) {
    auto* self = static_cast<AudioCapture*>(userdata);

    if (!info) {
        const QString message = QStringLiteral("Failed to get server info");
        self->setStreamError(message);
        self->streamState_.store(2, std::memory_order_release);
        emit self->errorOccurred(message);
        return;
    }

    const char* name =
        (self->deviceType_.load(std::memory_order_relaxed) == 1) ? info->default_source_name
                                                                 : info->default_sink_name;
    if (!name) {
        const QString message = QStringLiteral("No default audio device found");
        self->setStreamError(message);
        self->streamState_.store(2, std::memory_order_release);
        emit self->errorOccurred(message);
        return;
    }

    pa_operation* op = nullptr;
    if (self->deviceType_.load(std::memory_order_relaxed) == 1) {
        op = pa_context_get_source_info_by_name(c, name, &AudioCapture::source_info_callback, self);
    } else {
        op = pa_context_get_sink_info_by_name(c, name, &AudioCapture::sink_info_callback, self);
    }
    if (op)
        pa_operation_unref(op);
}

void AudioCapture::subscription_callback(pa_context* c, pa_subscription_event_type_t t, uint32_t idx,
                                         void* userdata) {
    auto* self = static_cast<AudioCapture*>(userdata);
    if (idx != self->targetIndex_ ||
        (t & PA_SUBSCRIPTION_EVENT_TYPE_MASK) == PA_SUBSCRIPTION_EVENT_REMOVE) {
        return;
    }
    const auto facility = t & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
    pa_operation* op = nullptr;
    if (facility == PA_SUBSCRIPTION_EVENT_SINK && self->targetIsSink_) {
        op = pa_context_get_sink_info_by_index(c, idx, &AudioCapture::sink_state_callback, self);
    } else if (facility == PA_SUBSCRIPTION_EVENT_SOURCE && !self->targetIsSink_) {
        op = pa_context_get_source_info_by_index(c, idx, &AudioCapture::source_state_callback, self);
    }
    if (op)
        pa_operation_unref(op);
}

void AudioCapture::sink_state_callback(pa_context*, const pa_sink_info* si, int is_last, void* userdata) {
    auto* self = static_cast<AudioCapture*>(userdata);
    if (is_last > 0 || !si)
        return;
    self->targetRunning_.store(si->state == PA_SINK_RUNNING, std::memory_order_relaxed);
}

void AudioCapture::source_state_callback(pa_context*, const pa_source_info* si, int is_last, void* userdata) {
    auto* self = static_cast<AudioCapture*>(userdata);
    if (is_last > 0 || !si)
        return;
    self->targetRunning_.store(si->state == PA_SOURCE_RUNNING, std::memory_order_relaxed);
}

void AudioCapture::context_state_callback(pa_context* c, void* userdata) {
    auto* self = static_cast<AudioCapture*>(userdata);

    switch (pa_context_get_state(c)) {
    case PA_CONTEXT_READY: {
        pa_context_set_subscribe_callback(c, &AudioCapture::subscription_callback, self);
        pa_operation* sub = pa_context_subscribe(
            c, static_cast<pa_subscription_mask_t>(PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SOURCE),
            nullptr, nullptr);
        if (sub)
            pa_operation_unref(sub);
        pa_operation* op = nullptr;
        if (self->options_.deviceName.isEmpty()) {
            // No explicit device: resolve the server default first, then
            // connect by name. The old list walk created one stream per
            // device and leaked all but the last.
            op = pa_context_get_server_info(c, &AudioCapture::server_info_callback, self);
        } else {
            const QByteArray utf8 = self->options_.deviceName.toUtf8();
            // A monitor source is still a source: connect to it directly.
            // Only a plain type-0 name is a sink whose monitor we resolve.
            const bool isSource = self->deviceType_.load(std::memory_order_relaxed) == 1
                                  || self->options_.deviceName.endsWith(QLatin1String(".monitor"));
            if (isSource) {
                op = pa_context_get_source_info_by_name(c, utf8.constData(),
                                                        &AudioCapture::source_info_callback, self);
            } else {
                op = pa_context_get_sink_info_by_name(c, utf8.constData(), &AudioCapture::sink_info_callback, self);
            }
        }
        if (op)
            pa_operation_unref(op);
        break;
    }
    case PA_CONTEXT_FAILED: {
        const QString message = QStringLiteral("PulseAudio context failed");
        self->setStreamError(message);
        self->streamState_.store(2, std::memory_order_release);
        emit self->errorOccurred(message);
        break;
    }
    default:
        break;
    }
}

#endif // !__linux__

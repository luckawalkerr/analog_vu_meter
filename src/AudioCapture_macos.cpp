#if defined(__APPLE__)

#include "AudioCapture.h"
#include "VuAudioDsp.h"

#include <algorithm>
#include <cmath>

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>

static constexpr float kMinVu = -22.0f;
static constexpr float kMaxVu = 3.0f;

namespace {

bool failAudioQueueStart(QString* errorOut, const QString& message, AudioQueueRef* queue,
                         std::atomic<bool>& running) {
    if (errorOut)
        *errorOut = message;
    if (*queue) {
        AudioQueueDispose(*queue, true);
        *queue = nullptr;
    }
    running.store(false, std::memory_order_relaxed);
    return false;
}

void resolveCurrentAudioDevice(const QString& deviceName, AudioQueueRef queue, OSStatus* statusOut,
                               QString* currentUIDOut) {
    if (!deviceName.isEmpty()) {
        CFStringRef deviceUID = CFStringCreateWithCString(
            kCFAllocatorDefault, deviceName.toUtf8().constData(), kCFStringEncodingUTF8);
        if (!deviceUID) {
            *statusOut = paramErr;
            return;
        }

        *statusOut =
            AudioQueueSetProperty(queue, kAudioQueueProperty_CurrentDevice, &deviceUID, sizeof(deviceUID));

        CFRelease(deviceUID);

        if (*statusOut != noErr)
            return;
        *currentUIDOut = deviceName;
        return;
    }

    // Get the default input device UID
    AudioDeviceID defaultInput = 0;
    AudioObjectPropertyAddress propertyAddress = {
        kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 dataSize = sizeof(defaultInput);
    if (AudioObjectGetPropertyData(
            kAudioObjectSystemObject, &propertyAddress, 0, nullptr, &dataSize, &defaultInput) == noErr) {
        CFStringRef deviceUID = nullptr;
        propertyAddress.mSelector = kAudioDevicePropertyDeviceUID;
        dataSize = sizeof(deviceUID);
        if (AudioObjectGetPropertyData(defaultInput, &propertyAddress, 0, nullptr, &dataSize, &deviceUID) ==
                noErr &&
            deviceUID) {
            *currentUIDOut = QString::fromCFString(deviceUID);
            CFRelease(deviceUID);
        }
    }
}

UInt32 audioDeviceChannelCount(AudioDeviceID deviceID, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress propertyAddress = {
        kAudioDevicePropertyStreamConfiguration, scope, kAudioObjectPropertyElementMain};

    UInt32 dataSize = 0;
    if (AudioObjectGetPropertyDataSize(deviceID, &propertyAddress, 0, nullptr, &dataSize) != noErr)
        return 0;

    if (dataSize < sizeof(AudioBufferList))
        return 0;
    std::vector<UInt8> bufferListData(dataSize);
    AudioBufferList* bufferList = reinterpret_cast<AudioBufferList*>(bufferListData.data());

    if (AudioObjectGetPropertyData(deviceID, &propertyAddress, 0, nullptr, &dataSize, bufferList) != noErr)
        return 0;
    if (dataSize < sizeof(UInt32))
        return 0;

    const UInt32 maxBuffers =
        (dataSize - sizeof(UInt32)) / sizeof(AudioBuffer) + 1;
    const UInt32 count = std::min(bufferList->mNumberBuffers, maxBuffers);
    UInt32 channels = 0;
    for (UInt32 i = 0; i < count; ++i) {
        channels += bufferList->mBuffers[i].mNumberChannels;
    }
    return channels;
}

QString audioDeviceStringProperty(AudioDeviceID deviceID, AudioObjectPropertySelector selector,
                                  const QString& fallback) {
    AudioObjectPropertyAddress propertyAddress = {
        selector, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};

    CFStringRef cfString = nullptr;
    UInt32 dataSize = sizeof(cfString);
    if (AudioObjectGetPropertyData(deviceID, &propertyAddress, 0, nullptr, &dataSize, &cfString) == noErr &&
        cfString) {
        QString value = QString::fromCFString(cfString);
        CFRelease(cfString);
        return value;
    }
    return fallback;
}

void appendAudioDevicesForScope(QString* out, const std::vector<AudioDeviceID>& devices,
                                AudioObjectPropertyScope scope, AudioDeviceID defaultDevice,
                                const QString& label) {
    for (AudioDeviceID deviceID : devices) {
        const UInt32 channels = audioDeviceChannelCount(deviceID, scope);
        if (channels == 0)
            continue;

        const QString name =
            audioDeviceStringProperty(deviceID, kAudioDevicePropertyDeviceNameCFString, QStringLiteral("Unknown"));
        const QString uid = audioDeviceStringProperty(deviceID, kAudioDevicePropertyDeviceUID, QString());
        const bool isDefault = (deviceID == defaultDevice);

        out->append(QStringLiteral("%1: %2%3\n").arg(label).arg(name).arg(isDefault ? "   [DEFAULT]" : ""));
        out->append(QStringLiteral("  UID: %1\n").arg(uid));
        out->append(QStringLiteral("  Channels: %1\n\n").arg(channels));
    }
}

} // namespace

AudioCapture::AudioCapture(const Options& options, QObject* parent)
    : QObject(parent), options_(options), currentDeviceUID_(options.deviceName) {
    const bool refValid = std::isfinite(options_.referenceDbfs);
    refDbfs_.store(refValid ? options_.referenceDbfs : -14.0, std::memory_order_relaxed);
    refDbfsOverride_.store(refValid && options_.referenceDbfsOverride, std::memory_order_relaxed);
    deviceType_.store(options_.deviceType, std::memory_order_relaxed);
}

AudioCapture::~AudioCapture() { stop(); }

bool AudioCapture::start(QString* errorOut) {
    if (running_.exchange(true)) {
        return true;
    }

    // Set up audio format - 32-bit float, stereo, at requested sample rate
    AudioStreamBasicDescription format = {};
    format.mSampleRate = options_.sampleRate;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    format.mBitsPerChannel = 32;
    format.mChannelsPerFrame = 2; // Stereo
    format.mBytesPerFrame = format.mChannelsPerFrame * sizeof(float);
    format.mFramesPerPacket = 1;
    format.mBytesPerPacket = format.mBytesPerFrame;

    // Create the audio queue for input
    OSStatus status = AudioQueueNewInput(
        &format,
        [](void* inUserData,
           AudioQueueRef inAQ,
           AudioQueueBufferRef inBuffer,
           const AudioTimeStamp* inStartTime,
           UInt32 inNumberPacketDescriptions,
           const AudioStreamPacketDescription* inPacketDescs) {
            // Bridge to our static callback
            AudioCapture::audioInputCallback(inUserData,
                                             inAQ,
                                             reinterpret_cast<AudioQueueBuffer*>(inBuffer),
                                             inStartTime,
                                             inNumberPacketDescriptions,
                                             inPacketDescs);
        },
        this,
        nullptr, // Run loop (null = use internal thread)
        nullptr, // Run loop mode
        0,       // Reserved
        &audioQueue_);

    if (status != noErr) {
        // Queue creation failed: nothing to dispose (matches original path).
        AudioQueueRef noQueue = nullptr;
        return failAudioQueueStart(errorOut, QStringLiteral("Failed to create audio input queue: %1").arg(status),
                                   &noQueue, running_);
    }

    // If a specific device is requested or if we want system output (loopback)
    // Note: macOS system audio loopback requires special handling or third-party extensions
    OSStatus deviceStatus = noErr;
    resolveCurrentAudioDevice(options_.deviceName, audioQueue_, &deviceStatus, &currentDeviceUID_);
    if (deviceStatus != noErr)
        return failAudioQueueStart(errorOut, QStringLiteral("Failed to set audio device: %1").arg(deviceStatus),
                                   &audioQueue_, running_);

    // Allocate and enqueue buffers
    UInt32 bufferSize = options_.framesPerBuffer * format.mBytesPerFrame;

    for (int i = 0; i < kNumBuffers; ++i) {
        status =
            AudioQueueAllocateBuffer(audioQueue_, bufferSize, reinterpret_cast<AudioQueueBufferRef*>(&buffers_[i]));
        if (status != noErr)
            return failAudioQueueStart(errorOut, QStringLiteral("Failed to allocate audio buffer: %1").arg(status),
                                       &audioQueue_, running_);

        status = AudioQueueEnqueueBuffer(audioQueue_, reinterpret_cast<AudioQueueBufferRef>(buffers_[i]), 0, nullptr);
        if (status != noErr)
            return failAudioQueueStart(errorOut, QStringLiteral("Failed to enqueue audio buffer: %1").arg(status),
                                       &audioQueue_, running_);
    }

    // Start the queue
    status = AudioQueueStart(audioQueue_, nullptr);
    if (status != noErr)
        return failAudioQueueStart(errorOut, QStringLiteral("Failed to start audio queue: %1").arg(status),
                                   &audioQueue_, running_);

    if (errorOut) {
        *errorOut = QString();
    }
    return true;
}

void AudioCapture::stop() {
    if (!running_.exchange(false)) {
        return;
    }

    if (audioQueue_) {
        AudioQueueStop(audioQueue_, true);
        AudioQueueDispose(audioQueue_, true);
        audioQueue_ = nullptr;
    }

    for (int i = 0; i < kNumBuffers; ++i) {
        buffers_[i] = nullptr;
    }
}

bool AudioCapture::switchDevice(const QString& deviceUID, QString* errorOut) {
    // Stop current capture
    stop();

    // Reset smoothed values and target; the callback consumes the reset so
    // the UI never writes state concurrently with an in-flight callback.
    dspResetRequested_.store(true, std::memory_order_release);
    targetLeftVuDb_.store(kMinVu, std::memory_order_relaxed);
    targetRightVuDb_.store(kMinVu, std::memory_order_relaxed);
    vuResetRequested_.store(true, std::memory_order_release);

    // Update options with new device
    options_.deviceName = deviceUID;

    // Restart with new device
    bool success = start(errorOut);

    if (success) {
        currentDeviceUID_ = deviceUID;
        emit deviceChanged(deviceUID);
    }

    return success;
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

void AudioCapture::setVuRange(float minVu, float maxVu) {
    if (!std::isfinite(minVu) || !std::isfinite(maxVu) || !(minVu < maxVu))
        return;
    minVu_.store(minVu, std::memory_order_relaxed);
    maxVu_.store(maxVu, std::memory_order_relaxed);
}

float AudioCapture::minVu() const { return minVu_.load(std::memory_order_relaxed); }

float AudioCapture::maxVu() const { return maxVu_.load(std::memory_order_relaxed); }

float AudioCapture::ballisticsMobilityPos() const { return mobilityPos_.load(std::memory_order_relaxed); }

float AudioCapture::ballisticsMobilityNeg() const { return mobilityNeg_.load(std::memory_order_relaxed); }

QList<AudioCapture::DeviceInfo> AudioCapture::enumerateInputDevices() {
    QList<DeviceInfo> result;

    AudioObjectPropertyAddress propertyAddress = {
        kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};

    UInt32 dataSize = 0;
    OSStatus status = AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &propertyAddress, 0, nullptr, &dataSize);

    if (status != noErr) {
        return result;
    }

    UInt32 deviceCount = dataSize / sizeof(AudioDeviceID);
    std::vector<AudioDeviceID> devices(deviceCount);

    status =
        AudioObjectGetPropertyData(kAudioObjectSystemObject, &propertyAddress, 0, nullptr, &dataSize, devices.data());

    if (status != noErr) {
        return result;
    }

    // Get default input device
    AudioDeviceID defaultInput = 0;
    propertyAddress.mSelector = kAudioHardwarePropertyDefaultInputDevice;
    dataSize = sizeof(defaultInput);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &propertyAddress, 0, nullptr, &dataSize, &defaultInput);

    for (AudioDeviceID deviceID : devices) {
        const UInt32 inputChannels =
            audioDeviceChannelCount(deviceID, kAudioDevicePropertyScopeInput);
        if (inputChannels == 0)
            continue;

        DeviceInfo info;
        info.channels = static_cast<int>(inputChannels);
        info.isInput = true;
        info.isDefault = (deviceID == defaultInput);
        info.name =
            audioDeviceStringProperty(deviceID, kAudioDevicePropertyDeviceNameCFString, QStringLiteral("Unknown Device"));
        info.uid = audioDeviceStringProperty(deviceID, kAudioDevicePropertyDeviceUID, QString());

        result.append(info);
    }

    return result;
}

QString AudioCapture::listDevicesString() {
    QString out;
    out += "CoreAudio devices:\n\n";

    AudioObjectPropertyAddress propertyAddress = {
        kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};

    UInt32 dataSize = 0;
    OSStatus status = AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &propertyAddress, 0, nullptr, &dataSize);

    if (status != noErr) {
        return "Failed to get audio devices\n";
    }

    UInt32 deviceCount = dataSize / sizeof(AudioDeviceID);
    std::vector<AudioDeviceID> devices(deviceCount);

    status =
        AudioObjectGetPropertyData(kAudioObjectSystemObject, &propertyAddress, 0, nullptr, &dataSize, devices.data());

    if (status != noErr) {
        return "Failed to enumerate audio devices\n";
    }

    // Get default input device
    AudioDeviceID defaultInput = 0;
    propertyAddress.mSelector = kAudioHardwarePropertyDefaultInputDevice;
    dataSize = sizeof(defaultInput);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &propertyAddress, 0, nullptr, &dataSize, &defaultInput);

    // Get default output device
    AudioDeviceID defaultOutput = 0;
    propertyAddress.mSelector = kAudioHardwarePropertyDefaultOutputDevice;
    dataSize = sizeof(defaultOutput);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &propertyAddress, 0, nullptr, &dataSize, &defaultOutput);

    out += "=== Input Devices ===\n";
    appendAudioDevicesForScope(&out, devices, kAudioDevicePropertyScopeInput, defaultInput, QStringLiteral("Input"));

    out += "=== Output Devices ===\n";
    appendAudioDevicesForScope(&out, devices, kAudioDevicePropertyScopeOutput, defaultOutput,
                               QStringLiteral("Output"));

    out += "\nUsage:\n";
    out += "  --device-type 0   Use system output (requires loopback driver like BlackHole)\n";
    out += "  --device-type 1   Use microphone input\n";
    out += "  --device-name <uid>   Use specific device by UID\n";
    out += "\nNote: To capture system audio on macOS, install a loopback driver like\n";
    out += "BlackHole (https://github.com/ExistentialAudio/BlackHole) and configure\n";
    out += "it as a multi-output device in Audio MIDI Setup.\n";

    return out;
}

// -------- CoreAudio callback --------

void AudioCapture::audioInputCallback(void* inUserData,
                                      AudioQueueRef inAQ,
                                      AudioQueueBuffer* inBuffer,
                                      const void* inStartTime,
                                      unsigned int inNumberPacketDescriptions,
                                      const void* inPacketDescs) {
    (void)inStartTime;
    (void)inNumberPacketDescriptions;
    (void)inPacketDescs;

    auto* self = static_cast<AudioCapture*>(inUserData);

    if (!self->running_.load(std::memory_order_relaxed)) {
        return;
    }

    AudioQueueBufferRef buffer = reinterpret_cast<AudioQueueBufferRef>(inBuffer);

    const float* data = static_cast<const float*>(buffer->mAudioData);
    const unsigned int frames = buffer->mAudioDataByteSize / (2 * sizeof(float)); // stereo

    self->processAudioBuffer(data, frames, 2, static_cast<float>(self->options_.sampleRate));

    // Re-enqueue the buffer
    AudioQueueEnqueueBuffer(inAQ, buffer, 0, nullptr);
}

void AudioCapture::processAudioBuffer(const float* data, unsigned int frames, unsigned int channels, float sampleRate) {
    if (dspResetRequested_.exchange(false, std::memory_order_acq_rel)) {
        rmsL_smooth_ = 0.0f;
        rmsR_smooth_ = 0.0f;
        prevL_ = 0.0f;
        prevR_ = 0.0f;
        meterAwake_ = false;
    }

    const float minVu = minVu_.load(std::memory_order_relaxed);
    const float maxVu = maxVu_.load(std::memory_order_relaxed);

    VuReferenceOptions ref;
    ref.referenceDbfs = refDbfs_.load(std::memory_order_relaxed);
    ref.referenceDbfsOverride = refDbfsOverride_.load(std::memory_order_relaxed);
    ref.deviceType = deviceType_.load(std::memory_order_relaxed);

    VuAudioDspState dspState;
    dspState.rmsL_smooth = rmsL_smooth_;
    dspState.rmsR_smooth = rmsR_smooth_;
    dspState.meterAwake = meterAwake_;

    float targetL = minVu;
    float targetR = minVu;
    bool wokeUp = false;
    processInterleavedFloatAudioToTargets(data,
                                          frames,
                                          channels,
                                          sampleRate,
                                          ref,
                                          dspState,
                                          minVu,
                                          maxVu,
                                          targetL,
                                          targetR,
                                          wokeUp);

    rmsL_smooth_ = dspState.rmsL_smooth;
    rmsR_smooth_ = dspState.rmsR_smooth;
    meterAwake_ = dspState.meterAwake;

    targetLeftVuDb_.store(targetL, std::memory_order_relaxed);
    targetRightVuDb_.store(targetR, std::memory_order_relaxed);
    if (wokeUp)
        vuResetRequested_.store(true, std::memory_order_release);
}

#endif // __APPLE__

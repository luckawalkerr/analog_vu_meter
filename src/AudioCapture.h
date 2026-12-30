#pragma once

#include <QList>
#include <QObject>
#include <QString>

#include <atomic>
#include <mutex>
#include <thread>

#include "VUBallistics.h"

#include "VuAudioDsp.h"

#include <vector>

#if defined(__APPLE__)
// Forward declarations for CoreAudio types
struct AudioQueueBuffer;
typedef struct OpaqueAudioQueue* AudioQueueRef;
#else
// Forward declarations for PulseAudio types
struct pa_mainloop;
struct pa_mainloop_api;
struct pa_context;
struct pa_stream;
struct pa_sink_info;
struct pa_source_info;
struct pa_server_info;
struct pa_time_event;
struct timeval;
#include <pulse/def.h>
#endif

class QTimer;

class AudioCapture final : public QObject {
    Q_OBJECT

  public:
    // Device information structure for UI enumeration
    struct DeviceInfo {
        QString name;        // Human-readable name
        QString uid;         // Unique identifier (device UID on macOS, device name on Linux)
        int channels = 0;    // Number of channels
        bool isInput = true; // true for input devices, false for output
        bool isDefault = false;
    };

    struct Options final {
        int deviceIndex = -1; // unused in libpulse path, retained for compatibility
        double referenceDbfs = -14.0;
        bool referenceDbfsOverride = false;
        int sampleRate = 48000;
        unsigned long framesPerBuffer = 1024;

        // Optional: override device name (sink or source on Linux, device UID on macOS)
        QString deviceName;

        // 0 = sink monitor/system output, 1 = source/microphone
        int deviceType = 0;
    };

    explicit AudioCapture(const Options& options, QObject* parent = nullptr);
    ~AudioCapture() override;

    bool start(QString* errorOut = nullptr);
    void stop();

    // Switch to a different audio device at runtime
    bool switchDevice(const QString& deviceUID, QString* errorOut = nullptr);

    // Get the currently active device UID
    QString currentDeviceUID() const;

    // Get/set reference dBFS for 0 VU calibration
    double referenceDbfs() const;
    void setReferenceDbfs(double value);

    // Physical scale limits used by the DSP clamps. Defaults match the
    // built-in meter face; MainWindow overrides them with the active
    // skin's skin.ini MinLevel/MaxLevel. Ignored if minVu >= maxVu.
    static constexpr float kDefaultMinVu = -22.0f;
    static constexpr float kDefaultMaxVu = 3.0f;
    void setVuRange(float minVu, float maxVu);
    void setBallisticsMobility(float mobilityPos, float mobilityNeg);

    // Alvo do VU calculado no thread de áudio (sem a mola). A mola roda no
    // timer da GUI para a animação não depender do quantum/latência.
    float targetLeftVuDb() const;
    float targetRightVuDb() const;
    // True uma vez quando o medidor acorda/reseta: a GUI deve resetar a mola.
    bool consumeVuReset();
    float minVu() const;
    float maxVu() const;
    float ballisticsMobilityPos() const;
    float ballisticsMobilityNeg() const;

    // Get list of available input devices (for UI)
    static QList<DeviceInfo> enumerateInputDevices();

    // Legacy: string output for command line
    static QString listDevicesString();

  signals:
    void errorOccurred(const QString& message);
    void deviceChanged(const QString& deviceUID);
    // Emitted asynchronously when a runtime switchDevice() finishes.
    void deviceSwitchFinished(const QString& deviceUID, bool ok, const QString& error);

  private:
#if defined(__APPLE__)
    // CoreAudio callback
    static void audioInputCallback(void* inUserData,
                                   AudioQueueRef inAQ,
                                   AudioQueueBuffer* inBuffer,
                                   const void* inStartTime,
                                   unsigned int inNumberPacketDescriptions,
                                   const void* inPacketDescs);

    void processAudioBuffer(const float* data, unsigned int frames, unsigned int channels, float sampleRate);
#else
    // PulseAudio callbacks
    static void context_state_callback(pa_context* c, void* userdata);
    static void server_info_callback(pa_context* c, const pa_server_info* info, void* userdata);
    static void sink_info_callback(pa_context* c, const pa_sink_info* si, int is_last, void* userdata);
    static void source_info_callback(pa_context* c, const pa_source_info* si, int is_last, void* userdata);
    static void subscription_callback(pa_context* c, pa_subscription_event_type_t t, uint32_t idx,
                                      void* userdata);
    static void sink_state_callback(pa_context* c, const pa_sink_info* si, int is_last, void* userdata);
    static void source_state_callback(pa_context* c, const pa_source_info* si, int is_last, void* userdata);
    static void stream_state_callback(pa_stream* s, void* userdata);
    static void stream_read_callback(pa_stream* s, size_t length, void* userdata);

    // Idle watchdog: PulseAudio stops delivering data when the sink goes
    // idle, which used to freeze the needle mid-fall. This timer runs on
    // the same mainloop thread as stream_read_callback (no race) and
    // feeds silence through the normal DSP path so the needle still
    // settles at the batente.
    static void idle_timeout_callback(pa_mainloop_api* api, pa_time_event* e, const struct timeval* tv,
                                      void* userdata);
    void armIdleWatchdog();
    void disarmIdleWatchdog();
#endif

  private:
    Options options_;
    QString currentDeviceUID_;

    // Last async failure message; protected because it is written on the PA
    // thread and read by switchDevice on the UI thread.
    std::mutex errorMutex_;
    QString lastErrorMessage_;
    void setStreamError(const QString& message) {
        std::lock_guard<std::mutex> lock(errorMutex_);
        lastErrorMessage_ = message;
    }

    // Audio-thread copies of options that can change while capture is running.
    std::atomic<double> refDbfs_{-14.0};
    std::atomic<bool> refDbfsOverride_{false};
    std::atomic<int> deviceType_{0};

    std::atomic<float> targetLeftVuDb_{-22.0f};
    std::atomic<float> targetRightVuDb_{-22.0f};
    std::atomic<bool> vuResetRequested_{false};

    // Active skin's scale limits (see setVuRange). Atomic: written by the
    // UI thread on skin change, read on the PulseAudio callback thread.
    std::atomic<float> minVu_{kDefaultMinVu};
    std::atomic<float> maxVu_{kDefaultMaxVu};
    std::atomic<float> mobilityPos_{0.10f};
    std::atomic<float> mobilityNeg_{0.05f};

    std::atomic<bool> running_{false};
    std::atomic<bool> vuChanged_{false};

#if defined(__APPLE__)
    AudioQueueRef audioQueue_ = nullptr;
    static constexpr int kNumBuffers = 3;
    AudioQueueBuffer* buffers_[kNumBuffers] = {};

    // Smoothed RMS values (persistent across callbacks)
    float rmsL_smooth_ = 0.0f;
    float rmsR_smooth_ = 0.0f;
    float prevL_ = 0.0f;
    float prevR_ = 0.0f;
    bool meterAwake_ = false;
    std::atomic<bool> dspResetRequested_{false};
#else
    std::thread thread_;
    pa_mainloop* mainloop_ = nullptr;
    pa_context* context_ = nullptr;
    pa_stream* stream_ = nullptr;

    // Async stream setup result: 0 = pending, 1 = ready, 2 = failed.
    std::atomic<int> streamState_{0};

    // DSP state por instância (mesmo padrão do backend macOS).
    // Antes eram 'static' dentro do callback, sobreviviam ao switchDevice
    // e causavam click na troca de dispositivo.
    VuAudioDspState dspState_;
    std::vector<float> floatBuffer_;

    // Asynchronous device switch polling (GUI thread only).
    QTimer* switchTimer_ = nullptr;
    QString pendingSwitchUid_;
    bool switchInProgress_ = false;
    void pollDeviceSwitch();
    void finishDeviceSwitch(const QString& deviceUID, bool ok, const QString& error);

    // Watchdog state (PA mainloop thread only, except the atomic clock).
    std::atomic<qint64> lastCallbackMs_{0};
    pa_time_event* idleEvent_ = nullptr;
    std::vector<float> silenceBuffer_;
    // Estado do dispositivo alvo (PA mainloop thread). O watchdog só pode
    // alimentar silêncio quando o alvo não está RUNNING: quantum grande
    // entrega áudio em rajadas separadas por mais de 50 ms, e sem isso o
    // watchdog confunde a pausa entre rajadas com sink suspenso.
    uint32_t targetIndex_ = static_cast<uint32_t>(-1);
    bool targetIsSink_ = true;
    std::atomic<bool> targetRunning_{false};
#endif

};

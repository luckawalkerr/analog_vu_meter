#include "AudioCapture.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>

#include <cmath>
#include <cstdio>
#include <limits>

namespace {
int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

void testVuRange(AudioCapture& capture) {
    check(capture.minVu() == AudioCapture::kDefaultMinVu &&
              capture.maxVu() == AudioCapture::kDefaultMaxVu,
          "default range preserved");

    capture.setVuRange(-20.0f, 3.5f);
    check(capture.minVu() == -20.0f && capture.maxVu() == 3.5f, "valid range applied");

    capture.setVuRange(std::numeric_limits<float>::quiet_NaN(), 3.0f);
    check(capture.minVu() == -20.0f && capture.maxVu() == 3.5f, "NaN min rejected");

    capture.setVuRange(-10.0f, std::numeric_limits<float>::infinity());
    check(capture.minVu() == -20.0f && capture.maxVu() == 3.5f, "infinite max rejected");

    capture.setVuRange(3.5f, -20.0f);
    check(capture.minVu() == -20.0f && capture.maxVu() == 3.5f, "inverted range rejected");
}

void testSwitchDeviceSmoke(AudioCapture& capture, QCoreApplication& app) {
    // switchDevice must return without sleeping on the PulseAudio stream setup,
    // then either fail synchronously or report completion asynchronously.
    bool gotFinished = false;
    bool finishedOk = false;
    QString finishedUid;
    QString finishedError;
    QObject::connect(&capture, &AudioCapture::deviceSwitchFinished, &app,
                     [&](const QString& uid, bool ok, const QString& error) {
                         gotFinished = true;
                         finishedOk = ok;
                         finishedUid = uid;
                         finishedError = error;
                     });
    const QString fakeUid = QStringLiteral("analog-vu-test-missing-source");
    QString switchError;
    QElapsedTimer switchTimer;
    switchTimer.start();
    const bool started = capture.switchDevice(fakeUid, &switchError);
    check(switchTimer.elapsed() < 250, "switchDevice returns without blocking the GUI thread");
    if (!started) {
        check(!switchError.isEmpty(), "synchronous switch failure reports an error");
        return;
    }
    if (!gotFinished) {
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        timeout.setInterval(3000);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        QObject::connect(&capture, &AudioCapture::deviceSwitchFinished, &loop, &QEventLoop::quit);
        timeout.start();
        loop.exec();
    }
    check(gotFinished, "async device switch emits deviceSwitchFinished");
    check(finishedUid == fakeUid, "async switch signal carries requested UID");
    check(!finishedOk && !finishedError.isEmpty(), "missing PulseAudio source reports failure");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    AudioCapture capture(AudioCapture::Options{});
    testVuRange(capture);
    testSwitchDeviceSmoke(capture, app);
    capture.stop();
    std::printf(failures == 0 ? "test_audio_capture OK\n" : "test_audio_capture FAILED\n");
    return failures == 0 ? 0 : 1;
}

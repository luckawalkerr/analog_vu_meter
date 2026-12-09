#include <QApplication>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QTextStream>

#include "AudioCapture.h"
#include "MainWindow.h"

namespace {

AudioCapture::Options optionsFromParser(const QCommandLineParser& parser,
                                        const QCommandLineOption& deviceOpt,
                                        const QCommandLineOption& deviceNameOpt,
                                        const QCommandLineOption& deviceTypeOpt,
                                        const QCommandLineOption& refOpt) {
    AudioCapture::Options options;

    // Legacy device index (unused but kept for compatibility)
    if (parser.isSet(deviceOpt)) {
        bool ok = false;
        const int idx = parser.value(deviceOpt).toInt(&ok);
        if (ok) {
            options.deviceIndex = idx;
        }
    }

    // Device name/UID
    if (parser.isSet(deviceNameOpt)) {
        options.deviceName = parser.value(deviceNameOpt);
    }

    if (parser.isSet(deviceTypeOpt)) {
        bool ok = false;
        const int type = parser.value(deviceTypeOpt).toInt(&ok);
        if (ok) {
            options.deviceType = type;
        }
    }

    if (parser.isSet(refOpt)) {
        bool ok = false;
        const double ref = parser.value(refOpt).toDouble(&ok);
        if (ok) {
            options.referenceDbfs = ref;
            options.referenceDbfsOverride = true;
        }
    }

    return options;
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName("AnalogVUMeterQt");
    QCoreApplication::setApplicationVersion("0.1.0");

    QCommandLineParser parser;
#if defined(__APPLE__)
    parser.setApplicationDescription("Analog stereo VU meter (Qt 6 + CoreAudio)");
#else
    parser.setApplicationDescription("Analog stereo VU meter (Qt 6 + PulseAudio)");
#endif
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption listDevicesOpt(QStringList() << "list-devices", "List audio devices and exit.");
    QCommandLineOption deviceOpt(QStringList() << "device", "Audio device index (legacy, unused).", "index");
#if defined(__APPLE__)
    QCommandLineOption deviceNameOpt(QStringList() << "device-name", "Audio device UID.", "uid");
#else
    QCommandLineOption deviceNameOpt(QStringList() << "device-name", "PulseAudio device name (sink/source).", "name");
#endif
    QCommandLineOption deviceTypeOpt(
        QStringList() << "device-type", "Device type: 0=system output, 1=microphone.", "type", "0");
    QCommandLineOption refOpt(QStringList() << "ref-dbfs", "Reference dBFS for 0 VU.", "db", "-14");

    parser.addOption(listDevicesOpt);
    parser.addOption(deviceOpt);
    parser.addOption(deviceNameOpt);
    parser.addOption(deviceTypeOpt);
    parser.addOption(refOpt);

    parser.process(app);

    if (parser.isSet(listDevicesOpt)) {
        QTextStream(stdout) << AudioCapture::listDevicesString();
        return 0;
    }

    const AudioCapture::Options options =
        optionsFromParser(parser, deviceOpt, deviceNameOpt, deviceTypeOpt, refOpt);

    MainWindow w(options);
    w.show();

    return app.exec();
}

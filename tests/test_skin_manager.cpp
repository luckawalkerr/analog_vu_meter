#include "SkinManager.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QBuffer>
#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <cstdio>

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

quint32 crc32(const QByteArray& data) {
    quint32 crc = 0xFFFFFFFFu;
    for (char ch : data) {
        crc ^= static_cast<quint8>(ch);
        for (int i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
    }
    return crc ^ 0xFFFFFFFFu;
}

QByteArray tinyPng() {
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::red);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

QByteArray hugePng() {
    QByteArray png = tinyPng();
    const quint32 side = 10000;
    const int ihdr = png.indexOf("IHDR");
    if (ihdr < 0)
        return {};
    png[ihdr + 4] = static_cast<char>((side >> 24) & 0xFF);
    png[ihdr + 5] = static_cast<char>((side >> 16) & 0xFF);
    png[ihdr + 6] = static_cast<char>((side >> 8) & 0xFF);
    png[ihdr + 7] = static_cast<char>(side & 0xFF);
    png[ihdr + 8] = static_cast<char>((side >> 24) & 0xFF);
    png[ihdr + 9] = static_cast<char>((side >> 16) & 0xFF);
    png[ihdr + 10] = static_cast<char>((side >> 8) & 0xFF);
    png[ihdr + 11] = static_cast<char>(side & 0xFF);
    const QByteArray crcData = png.mid(ihdr, 4 + 13);
    const quint32 crc = crc32(crcData);
    png[ihdr + 17] = static_cast<char>((crc >> 24) & 0xFF);
    png[ihdr + 18] = static_cast<char>((crc >> 16) & 0xFF);
    png[ihdr + 19] = static_cast<char>((crc >> 8) & 0xFF);
    png[ihdr + 20] = static_cast<char>(crc & 0xFF);
    return png;
}

bool writeFile(const QString& path, const QByteArray& data) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
}

bool writeSkin(const QString& skinsRoot, const QString& id, const QByteArray& image) {
    const QDir dir(QDir(skinsRoot).filePath(id));
    if (!QDir().mkpath(dir.filePath(QStringLiteral("single"))))
        return false;
    for (const char* name : {"face.png", "needle.png", "cap.png"}) {
        if (!writeFile(dir.filePath(QStringLiteral("single/") + name), image))
            return false;
    }
    QJsonObject assets;
    assets.insert(QStringLiteral("face"), QStringLiteral("single/face.png"));
    assets.insert(QStringLiteral("needle"), QStringLiteral("single/needle.png"));
    assets.insert(QStringLiteral("cap"), QStringLiteral("single/cap.png"));
    QJsonObject calibration;
    calibration.insert(QStringLiteral("minAngle"), -47);
    calibration.insert(QStringLiteral("minLevel"), -20);
    calibration.insert(QStringLiteral("zeroAngle"), 18);
    calibration.insert(QStringLiteral("zeroLevel"), 0);
    calibration.insert(QStringLiteral("maxAngle"), 47);
    calibration.insert(QStringLiteral("maxLevel"), 3);
    calibration.insert(QStringLiteral("pivotX"), 310);
    calibration.insert(QStringLiteral("pivotY"), 362);
    calibration.insert(QStringLiteral("mobilityNeg"), 0.05);
    calibration.insert(QStringLiteral("mobilityPos"), 0.10);
    QJsonObject meter;
    meter.insert(QStringLiteral("assets"), assets);
    meter.insert(QStringLiteral("calibration"), calibration);
    QJsonObject meters;
    meters.insert(QStringLiteral("single"), meter);
    QJsonObject root;
    root.insert(QStringLiteral("schemaVersion"), 1);
    root.insert(QStringLiteral("name"), id);
    root.insert(QStringLiteral("type"), QStringLiteral("single"));
    root.insert(QStringLiteral("meters"), meters);
    return writeFile(dir.filePath(QStringLiteral("skin.json")),
                     QJsonDocument(root).toJson(QJsonDocument::Indented));
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    QTemporaryDir temp;
    check(temp.isValid(), "temp root");
    if (!temp.isValid())
        return 1;
    qputenv("XDG_DATA_HOME", temp.filePath(QStringLiteral("data")).toUtf8());

    const QString skinsRoot = SkinManager::skinsRootPath();
    check(QDir().mkpath(skinsRoot), "create skins root");
    check(writeSkin(skinsRoot, QStringLiteral("ok"), tinyPng()), "write valid skin");
    check(writeSkin(skinsRoot, QStringLiteral("huge"), hugePng()), "write oversized skin");

    SkinManager manager;
    manager.scan();

    const SkinManager::LoadedSkin good = manager.loadSkin(QStringLiteral("ok"));
    check(good.ok, "valid small skin loads");

    const SkinManager::LoadedSkin huge = manager.loadSkin(QStringLiteral("huge"));
    check(!huge.ok, "oversized image skin is rejected");
    bool warned = false;
    for (const QString& w : huge.warnings)
        warned = warned || w.contains(QStringLiteral("Image dimensions rejected"));
    check(warned, "oversized image reports dimension warning");

    std::printf(failures == 0 ? "test_skin_manager OK\n" : "test_skin_manager FAILED\n");
    return failures == 0 ? 0 : 1;
}

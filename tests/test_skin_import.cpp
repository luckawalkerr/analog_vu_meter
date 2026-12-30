#include "SkinImporter.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QVector>

#include <cstdio>
#include <vector>

#include <zip.h>

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

using Entries = QVector<QPair<QByteArray, QByteArray>>;

bool createZip(const QString& path, const Entries& entries) {
    int err = 0;
    zip_t* za = zip_open(path.toUtf8().constData(), ZIP_CREATE | ZIP_TRUNCATE, &err);
    if (!za)
        return false;
    bool ok = true;
    for (const auto& e : entries) {
        zip_source_t* src = zip_source_buffer(za, e.second.constData(),
                                              static_cast<zip_uint64_t>(e.second.size()), 0);
        if (!src || zip_file_add(za, e.first.constData(), src, ZIP_FL_ENC_UTF_8) < 0) {
            if (src)
                zip_source_free(src);
            ok = false;
            break;
        }
    }
    if (zip_close(za) != 0) {
        zip_discard(za);
        return false;
    }
    return ok;
}

Entries validEntries(const QByteArray& ini) {
    return {
        {"skin.ini", ini},
        {"0.png", "face"},
        {"1.png", "needle"},
        {"2.png", "cap"},
    };
}

QByteArray validIni() {
    return "[VU]\n"
           "MinAngle=-47\nMinLevel=-20\nZeroAngle=18\nZeroLevel=0\n"
           "MaxAngle=47\nMaxLevel=3\nPivotPointX=310\nPivotPointY=362\n"
           "MobilityNegative=0.05\nMobilityPositive=0.10\n";
}

QJsonObject readSkinJson(const QString& skinDir) {
    QFile f(QDir(skinDir).filePath(QStringLiteral("skin.json")));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

void testValidImport(const QTemporaryDir& root) {
    const QString zip = root.filePath(QStringLiteral("valid.zip"));
    check(createZip(zip, validEntries(validIni())), "create valid AIMP zip");
    SkinImporter importer;
    const SkinImporter::ImportResult r1 = importer.importAimpZip(zip);
    check(r1.ok, "valid AIMP zip imports");
    check(!r1.skinDir.isEmpty() && QDir(r1.skinDir).exists(), "imported skin directory exists");
    check(QFile::exists(QDir(r1.skinDir).filePath(QStringLiteral("single/face.png"))),
          "single asset copied");
    const QJsonObject json = readSkinJson(r1.skinDir);
    check(json.value(QStringLiteral("schemaVersion")).toInt() == 1, "skin.json schemaVersion written");
    const QJsonObject calib = json.value(QStringLiteral("meters"))
                                  .toObject()
                                  .value(QStringLiteral("single"))
                                  .toObject()
                                  .value(QStringLiteral("calibration"))
                                  .toObject();
    check(calib.value(QStringLiteral("minLevel")).toInt() == -20, "calibration minLevel preserved");

    const SkinImporter::ImportResult r2 = importer.importAimpZip(zip);
    check(r2.ok && r2.skinName != r1.skinName, "second import gets unique directory");
}

void testInvalidCalibrationFallsBack(const QTemporaryDir& root) {
    const QByteArray ini = "[VU]\n"
                           "MinAngle=-47\nMinLevel=0\nZeroAngle=18\nZeroLevel=0\n"
                           "MaxAngle=47\nMaxLevel=0\nPivotPointX=310\nPivotPointY=362\n"
                           "MobilityNegative=0\nMobilityPositive=0.10\n";
    const QString zip = root.filePath(QStringLiteral("badcalib.zip"));
    check(createZip(zip, validEntries(ini)), "create invalid-calibration zip");
    SkinImporter importer;
    const SkinImporter::ImportResult r = importer.importAimpZip(zip);
    check(r.ok, "invalid calibration still imports with defaults");
    bool warned = false;
    for (const QString& w : r.warnings)
        warned = warned || w.contains(QStringLiteral("Invalid calibration"));
    check(warned, "invalid calibration emits warning");
    const QJsonObject calib = readSkinJson(r.skinDir)
                                  .value(QStringLiteral("meters"))
                                  .toObject()
                                  .value(QStringLiteral("single"))
                                  .toObject()
                                  .value(QStringLiteral("calibration"))
                                  .toObject();
    check(calib.value(QStringLiteral("minLevel")).toInt() == -20 &&
              calib.value(QStringLiteral("maxLevel")).toInt() == 3,
          "invalid calibration falls back to built-in defaults");
}

void testHostileZips(const QTemporaryDir& root) {
    SkinImporter importer;
    const QString skinsRoot = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
                              QStringLiteral("/skins");
    const int before = QDir(skinsRoot).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).size();

    Entries many;
    many.reserve(258);
    many.push_back({"skin.ini", validIni()});
    for (int i = 0; i < 256; ++i)
        many.push_back({QByteArray("f") + QByteArray::number(i), "x"});
    const QString manyZip = root.filePath(QStringLiteral("many.zip"));
    check(createZip(manyZip, many), "create zip over entry limit");
    const SkinImporter::ImportResult rm = importer.importAimpZip(manyZip);
    check(!rm.ok && rm.error.contains(QStringLiteral("too many entries")), "entry limit rejects zip");
    const int after = QDir(skinsRoot).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).size();
    check(before == after, "rejected zip creates no skin directory");

    Entries traversal = validEntries(validIni());
    traversal.push_back({"../escape.txt", "bad"});
    const QString travZip = root.filePath(QStringLiteral("traversal.zip"));
    check(createZip(travZip, traversal), "create traversal zip");
    const SkinImporter::ImportResult rt = importer.importAimpZip(travZip);
    check(!rt.ok && rt.error.contains(QStringLiteral("Unsafe ZIP entry path")),
          "traversal entry is rejected");
    check(!QFile::exists(root.filePath(QStringLiteral("escape.txt"))), "traversal writes nothing outside");

    // Destination storage failure must not leave a partial skin directory.
    const QString blocker = root.filePath(QStringLiteral("not-a-dir"));
    QFile blockerFile(blocker);
    check(blockerFile.open(QIODevice::WriteOnly) && blockerFile.write("x") == 1,
          "create blocking file for storage failure");
    blockerFile.close();
    const QByteArray originalDataHome = qgetenv("XDG_DATA_HOME");
    qputenv("XDG_DATA_HOME", blocker.toUtf8());
    const QString goodZip = root.filePath(QStringLiteral("valid.zip"));
    const SkinImporter::ImportResult rf = importer.importAimpZip(goodZip);
    qputenv("XDG_DATA_HOME", originalDataHome);
    check(!rf.ok && rf.error.contains(QStringLiteral("Failed to create skins directory")),
          "unwritable destination rejects import cleanly");

    // Mid-staging copy failure must remove every staged asset and directory.
    const int beforeCopyFail = QDir(skinsRoot).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).size();
    qputenv("ANALOGVU_TEST_FAIL_COPY", "2.png");
    const SkinImporter::ImportResult rc = importer.importAimpZip(goodZip);
    qunsetenv("ANALOGVU_TEST_FAIL_COPY");
    check(!rc.ok && rc.error.contains(QStringLiteral("Failed to copy")),
          "forced copy failure aborts import");
    const int afterCopyFail = QDir(skinsRoot).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).size();
    check(beforeCopyFail == afterCopyFail, "failed staging leaves no skin directory");
    bool stagingLeft = false;
    for (const QString& name : QDir(skinsRoot).entryList(QDir::AllEntries | QDir::NoDotAndDotDot))
        stagingLeft = stagingLeft || name.startsWith(QStringLiteral(".import-"));
    check(!stagingLeft, "failed staging removes temporary directory");
}

} // namespace

int main() {
    QTemporaryDir root;
    check(root.isValid(), "temp test root");
    if (!root.isValid())
        return 1;
    qputenv("XDG_DATA_HOME", root.filePath(QStringLiteral("data")).toUtf8());
    testValidImport(root);
    testInvalidCalibrationFallsBack(root);
    testHostileZips(root);
    std::printf(failures == 0 ? "test_skin_import OK\n" : "test_skin_import FAILED\n");
    return failures == 0 ? 0 : 1;
}

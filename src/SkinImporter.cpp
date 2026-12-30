#include "SkinImporter.h"

#include "SafePath.h"
#include "VUMeterScale.h"
#include "VUMeterSkin.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <memory>

#if defined(ANALOGVU_HAS_LIBZIP) && (ANALOGVU_HAS_LIBZIP == 1)
#include <zip.h>
#endif

namespace {

QString sanitizedDirName(const QString& in) {
    QString out;
    out.reserve(in.size());
    for (const QChar ch : in) {
        if (ch.isLetterOrNumber() || ch == '_' || ch == '-' || ch == ' ') {
            out.push_back(ch);
        } else {
            out.push_back('_');
        }
    }
    out = out.trimmed();
    if (out.isEmpty())
        out = QStringLiteral("Skin");
    return out;
}

QDir findAimpRootDir(const QDir& extractedRoot) {
    const QFileInfoList entries = extractedRoot.entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries);
    if (entries.size() == 1 && entries[0].isDir()) {
        return QDir(entries[0].absoluteFilePath());
    }
    return extractedRoot;
}

QMap<QString, QString> lowerNameToActualFile(const QDir& dir) {
    QMap<QString, QString> map;
    const QFileInfoList files = dir.entryInfoList(QDir::Files);
    for (const QFileInfo& fi : files) {
        map.insert(fi.fileName().toLower(), fi.fileName());
    }
    return map;
}

#if defined(ANALOGVU_HAS_LIBZIP) && (ANALOGVU_HAS_LIBZIP == 1)
constexpr zip_uint64_t kMaxExtractedBytes = 100ULL * 1024ULL * 1024ULL;
constexpr zip_uint64_t kMaxZipEntries = 256;

struct ZipCloser {
    void operator()(zip_t* z) const noexcept {
        if (z)
            zip_close(z);
    }
};

struct ZipFileCloser {
    void operator()(zip_file_t* f) const noexcept {
        if (f)
            zip_fclose(f);
    }
};

using ZipPtr = std::unique_ptr<zip_t, ZipCloser>;
using ZipFilePtr = std::unique_ptr<zip_file_t, ZipFileCloser>;

bool isSafeZipEntryPath(const QString& entryName) {
    return isSafeRelativeAssetPath(entryName);
}

struct ExtractBudget {
    zip_uint64_t remaining = kMaxExtractedBytes;
};

bool setError(QString* errorOut, const QString& message) {
    if (errorOut)
        *errorOut = message;
    return false;
}

bool mkpathOrError(const QString& path, QString* errorOut) {
    if (QDir().mkpath(path))
        return true;
    return setError(errorOut, QStringLiteral("Failed to create directory: %1").arg(path));
}

bool extractEntryToFile(zip_t* za, zip_uint64_t index, const QString& entryName, const QString& outPath,
                        ExtractBudget& budget, QString* errorOut) {
    ZipFilePtr zf(zip_fopen_index(za, index, 0));
    if (!zf)
        return setError(errorOut, QStringLiteral("Failed to open ZIP entry: %1").arg(entryName));

    QSaveFile out(outPath);
    if (!out.open(QIODevice::WriteOnly))
        return setError(errorOut, QStringLiteral("Failed to write file: %1").arg(outPath));

    char buf[64 * 1024];
    while (true) {
        const zip_int64_t bytes = zip_fread(zf.get(), buf, sizeof(buf));
        if (bytes < 0)
            return setError(errorOut, QStringLiteral("Failed reading ZIP entry: %1").arg(entryName));
        if (bytes == 0)
            break;

        if (static_cast<zip_uint64_t>(bytes) > budget.remaining)
            return setError(errorOut, QStringLiteral("ZIP contents exceed size limit"));
        budget.remaining -= static_cast<zip_uint64_t>(bytes);

        if (out.write(buf, bytes) != bytes)
            return setError(errorOut, QStringLiteral("Short write: %1").arg(outPath));
    }

    if (!out.commit())
        return setError(errorOut, QStringLiteral("Failed to finalize file: %1").arg(outPath));
    return true;
}

// Extrai uma entrada. Retorna true para entrada ignorada (stat falhou ou nome vazio).
bool extractEntry(zip_t* za, zip_uint64_t index, const QDir& destDir, ExtractBudget& budget,
                  QString* errorOut) {
    zip_stat_t st;
    if (zip_stat_index(za, index, 0, &st) != 0)
        return true;

    const QString entryName = QString::fromUtf8(st.name ? st.name : "");
    if (entryName.isEmpty())
        return true;

    if (!isSafeZipEntryPath(entryName))
        return setError(errorOut, QStringLiteral("Unsafe ZIP entry path: %1").arg(entryName));

    QString outPath;
    if (!resolvePathUnderDir(destDir, entryName, &outPath))
        return setError(errorOut, QStringLiteral("Unsafe ZIP entry path: %1").arg(entryName));
    if (entryName.endsWith('/'))
        return mkpathOrError(outPath, errorOut);

    const QFileInfo outFi(outPath);
    const QDir parentDir = outFi.dir();
    if (!parentDir.exists() && !mkpathOrError(parentDir.absolutePath(), errorOut))
        return false;

    return extractEntryToFile(za, index, entryName, outPath, budget, errorOut);
}

class ZipReader {
  public:
    static bool extractAll(const QString& zipFilePath, const QDir& destDir, QString* errorOut) {
        if (!destDir.exists()) {
            if (!QDir().mkpath(destDir.absolutePath())) {
                if (errorOut)
                    *errorOut = QStringLiteral("Failed to create destination directory: %1").arg(destDir.absolutePath());
                return false;
            }
        }

        int err = 0;
        ZipPtr za(zip_open(zipFilePath.toUtf8().constData(), ZIP_RDONLY, &err));
        if (!za) {
            if (errorOut) {
                zip_error_t ze;
                zip_error_init_with_code(&ze, err);
                const QString msg = QString::fromUtf8(zip_error_strerror(&ze));
                zip_error_fini(&ze);
                *errorOut = QStringLiteral("Failed to open ZIP: %1 (%2)").arg(zipFilePath, msg);
            }
            return false;
        }

        const zip_int64_t n = zip_get_num_entries(za.get(), 0);
        if (n < 0)
            return setError(errorOut, QStringLiteral("Failed to read ZIP directory"));
        if (static_cast<zip_uint64_t>(n) > kMaxZipEntries)
            return setError(errorOut, QStringLiteral("ZIP contains too many entries"));
        ExtractBudget budget;
        for (zip_uint64_t i = 0; i < static_cast<zip_uint64_t>(n); ++i) {
            if (!extractEntry(za.get(), i, destDir, budget, errorOut))
                return false;
        }
        return true;
    }
};
#endif

bool tryCopyFile(const QString& srcPath, const QString& dstPath, QString* errorOut) {
    const QString failName = qEnvironmentVariable("ANALOGVU_TEST_FAIL_COPY");
    if (!failName.isEmpty() && QFileInfo(srcPath).fileName() == failName)
        return setError(errorOut, QStringLiteral("Failed to copy %1 -> %2").arg(srcPath, dstPath));
    if (QFileInfo(dstPath).exists()) {
        QFile::remove(dstPath);
    }
    if (!QFile::copy(srcPath, dstPath)) {
        if (errorOut)
            *errorOut = QStringLiteral("Failed to copy %1 -> %2").arg(srcPath, dstPath);
        return false;
    }
    return true;
}

int readIntAny(const QSettings& ini, const QStringList& keys, int fallback, QStringList* warnings) {
    for (const QString& k : keys) {
        const QVariant v = ini.value(k);
        if (!v.isValid())
            continue;
        bool ok = false;
        const int out = v.toInt(&ok);
        if (ok)
            return out;
        if (warnings)
            warnings->push_back(QStringLiteral("Invalid int for %1").arg(k));
    }
    return fallback;
}

qreal readRealAny(const QSettings& ini, const QStringList& keys, qreal fallback, QStringList* warnings) {
    for (const QString& k : keys) {
        const QVariant v = ini.value(k);
        if (!v.isValid())
            continue;
        bool ok = false;
        const qreal out = v.toDouble(&ok);
        if (ok)
            return out;
        if (warnings)
            warnings->push_back(QStringLiteral("Invalid real for %1").arg(k));
    }
    return fallback;
}

VUMeterCalibration parseCalibrationGroup(QSettings& ini, const QString& groupName, QStringList* warnings) {
    VUMeterCalibration c = defaultVUMeterCalibration();

    ini.beginGroup(groupName);
    c.minAngle = readIntAny(ini, {"MinAngle"}, c.minAngle, warnings);
    c.minLevel = readIntAny(ini, {"MinLevel"}, c.minLevel, warnings);
    c.zeroAngle = readIntAny(ini, {"ZeroAngle"}, c.zeroAngle, warnings);
    c.zeroLevel = readIntAny(ini, {"ZeroLevel"}, c.zeroLevel, warnings);
    c.maxAngle = readIntAny(ini, {"MaxAngle"}, c.maxAngle, warnings);
    c.maxLevel = readIntAny(ini, {"MaxLevel"}, c.maxLevel, warnings);
    c.pivotX = readIntAny(ini, {"PivotPointX"}, c.pivotX, warnings);
    c.pivotY = readIntAny(ini, {"PivotPointY"}, c.pivotY, warnings);
    c.mobilityNeg = readRealAny(ini, {"MobilityNegative"}, c.mobilityNeg, warnings);
    c.mobilityPos = readRealAny(ini, {"MobilityPositive"}, c.mobilityPos, warnings);
    ini.endGroup();

    if (!isValidVUMeterCalibration(c)) {
        if (warnings)
            warnings->push_back(QStringLiteral("Invalid calibration in [%1]; using defaults").arg(groupName));
        return defaultVUMeterCalibration();
    }
    return c;
}

VUMeterScaleTable buildScaleTableFromIni(QSettings& ini, const QString& groupName, const VUMeterCalibration& calib) {
    (void)ini;
    (void)groupName;
    return {{static_cast<float>(calib.minLevel), static_cast<float>(calib.minAngle)},
            {static_cast<float>(calib.zeroLevel), static_cast<float>(calib.zeroAngle)},
            {static_cast<float>(calib.maxLevel), static_cast<float>(calib.maxAngle)}};
}

QJsonObject calibrationToJson(const VUMeterCalibration& c) {
    QJsonObject o;
    o.insert(QStringLiteral("minAngle"), c.minAngle);
    o.insert(QStringLiteral("minLevel"), c.minLevel);
    o.insert(QStringLiteral("zeroAngle"), c.zeroAngle);
    o.insert(QStringLiteral("zeroLevel"), c.zeroLevel);
    o.insert(QStringLiteral("maxAngle"), c.maxAngle);
    o.insert(QStringLiteral("maxLevel"), c.maxLevel);
    o.insert(QStringLiteral("pivotX"), c.pivotX);
    o.insert(QStringLiteral("pivotY"), c.pivotY);
    o.insert(QStringLiteral("mobilityNeg"), c.mobilityNeg);
    o.insert(QStringLiteral("mobilityPos"), c.mobilityPos);
    return o;
}

QJsonArray scaleTableToJson(const VUMeterScaleTable& t) {
    QJsonArray a;
    for (const auto& p : t) {
        QJsonObject o;
        o.insert(QStringLiteral("level"), p.first);
        o.insert(QStringLiteral("angle"), p.second);
        a.push_back(o);
    }
    return a;
}

QJsonObject meterJson(const QString& face, const QString& needle, const QString& cap,
                      const VUMeterCalibration& calib, const VUMeterScaleTable& table) {
    QJsonObject assets;
    assets.insert(QStringLiteral("face"), face);
    assets.insert(QStringLiteral("needle"), needle);
    assets.insert(QStringLiteral("cap"), cap);

    QJsonObject o;
    o.insert(QStringLiteral("assets"), assets);
    o.insert(QStringLiteral("calibration"), calibrationToJson(calib));
    o.insert(QStringLiteral("scaleTable"), scaleTableToJson(table));
    return o;
}

struct SkinAssets {
    bool isStereo = false;
    QString s0, s1, s2;
    QString l0, l1, l2;
    QString r0, r1, r2;
};

bool resolveSkinAssets(const QMap<QString, QString>& fileMap, SkinAssets* out) {
    auto require = [&](const QString& key, QString* dest) -> bool {
        const auto it = fileMap.constFind(key);
        if (it == fileMap.constEnd())
            return false;
        *dest = it.value();
        return true;
    };

    const bool hasSingle = require(QStringLiteral("0.png"), &out->s0) &&
                           require(QStringLiteral("1.png"), &out->s1) &&
                           require(QStringLiteral("2.png"), &out->s2);

    const bool hasStereo = require(QStringLiteral("l_0.png"), &out->l0) &&
                           require(QStringLiteral("l_1.png"), &out->l1) &&
                           require(QStringLiteral("l_2.png"), &out->l2) &&
                           require(QStringLiteral("r_0.png"), &out->r0) &&
                           require(QStringLiteral("r_1.png"), &out->r1) &&
                           require(QStringLiteral("r_2.png"), &out->r2);

    out->isStereo = hasStereo;
    return hasStereo || hasSingle;
}

struct MeterSet {
    VUMeterCalibration singleCalib, leftCalib, rightCalib;
    VUMeterScaleTable singleTable, leftTable, rightTable;
};

MeterSet parseMeterSet(QSettings& ini, bool isStereo, QStringList* warnings) {
    MeterSet m;
    if (isStereo) {
        m.leftCalib = parseCalibrationGroup(ini, QStringLiteral("VU_L"), warnings);
        m.rightCalib = parseCalibrationGroup(ini, QStringLiteral("VU_R"), warnings);
        m.singleCalib = m.leftCalib;
        m.leftTable = buildScaleTableFromIni(ini, QStringLiteral("VU_L"), m.leftCalib);
        m.rightTable = buildScaleTableFromIni(ini, QStringLiteral("VU_R"), m.rightCalib);
        m.singleTable = m.leftTable;
    } else {
        m.singleCalib = parseCalibrationGroup(ini, QStringLiteral("VU"), warnings);
        m.leftCalib = m.singleCalib;
        m.rightCalib = m.singleCalib;
        m.singleTable = buildScaleTableFromIni(ini, QStringLiteral("VU"), m.singleCalib);
        m.leftTable = m.singleTable;
        m.rightTable = m.singleTable;
    }
    return m;
}

QString uniqueSkinDirName(const QDir& skinsRoot, const QString& baseName) {
    QString name = baseName;
    for (int i = 2; skinsRoot.exists(name); ++i)
        name = QStringLiteral("%1-%2").arg(baseName).arg(i);
    return name;
}

bool ensureStagingSubdirs(const QDir& skinDir, QString* errorOut) {
    if (QDir().mkpath(skinDir.filePath(QStringLiteral("single"))) &&
        QDir().mkpath(skinDir.filePath(QStringLiteral("stereo/left"))) &&
        QDir().mkpath(skinDir.filePath(QStringLiteral("stereo/right")))) {
        return true;
    }
    return setError(errorOut, QStringLiteral("Failed to create skin staging subdirectories"));
}

bool copyMeterAssets(const QDir& srcRoot, const QString& face, const QString& needle, const QString& cap,
                     const QString& destDir, QString* errorOut) {
    return tryCopyFile(srcRoot.filePath(face), QDir(destDir).filePath(QStringLiteral("face.png")), errorOut) &&
           tryCopyFile(srcRoot.filePath(needle), QDir(destDir).filePath(QStringLiteral("needle.png")), errorOut) &&
           tryCopyFile(srcRoot.filePath(cap), QDir(destDir).filePath(QStringLiteral("cap.png")), errorOut);
}

bool copySkinAssets(const QDir& aimpRoot, const SkinAssets& a, const QString& singleDir,
                    const QString& leftDir, const QString& rightDir, QString* errorOut) {
    if (a.isStereo) {
        return copyMeterAssets(aimpRoot, a.l0, a.l1, a.l2, leftDir, errorOut) &&
               copyMeterAssets(aimpRoot, a.r0, a.r1, a.r2, rightDir, errorOut) &&
               copyMeterAssets(aimpRoot, a.l0, a.l1, a.l2, singleDir, errorOut);
    }
    return copyMeterAssets(aimpRoot, a.s0, a.s1, a.s2, singleDir, errorOut) &&
           copyMeterAssets(aimpRoot, a.s0, a.s1, a.s2, leftDir, errorOut) &&
           copyMeterAssets(aimpRoot, a.s0, a.s1, a.s2, rightDir, errorOut);
}

QJsonObject buildSkinJson(const QString& name, bool isStereo, const QString& importedFrom, const MeterSet& m) {
    QJsonObject meters;
    meters.insert(QStringLiteral("single"),
                  meterJson(QStringLiteral("single/face.png"), QStringLiteral("single/needle.png"),
                            QStringLiteral("single/cap.png"), m.singleCalib, m.singleTable));

    QJsonObject stereo;
    stereo.insert(QStringLiteral("left"),
                  meterJson(QStringLiteral("stereo/left/face.png"), QStringLiteral("stereo/left/needle.png"),
                            QStringLiteral("stereo/left/cap.png"), m.leftCalib, m.leftTable));
    stereo.insert(QStringLiteral("right"),
                  meterJson(QStringLiteral("stereo/right/face.png"), QStringLiteral("stereo/right/needle.png"),
                            QStringLiteral("stereo/right/cap.png"), m.rightCalib, m.rightTable));
    meters.insert(QStringLiteral("stereo"), stereo);

    QJsonObject root;
    root.insert(QStringLiteral("schemaVersion"), 1);
    root.insert(QStringLiteral("name"), name);
    root.insert(QStringLiteral("type"), isStereo ? QStringLiteral("stereo") : QStringLiteral("single"));
    root.insert(QStringLiteral("meters"), meters);
    root.insert(QStringLiteral("importedFrom"), importedFrom);
    return root;
}

bool writeSkinJson(const QDir& skinDir, const QJsonObject& root, QString* errorOut) {
    QSaveFile jsonFile(skinDir.filePath(QStringLiteral("skin.json")));
    const QByteArray data = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (!jsonFile.open(QIODevice::WriteOnly)) {
        if (errorOut)
            *errorOut = QStringLiteral("Failed to open skin.json for writing");
        return false;
    }
    if (jsonFile.write(data) != data.size() || !jsonFile.commit()) {
        if (errorOut)
            *errorOut = QStringLiteral("Failed to write skin.json");
        return false;
    }
    return true;
}

bool copyAssetsAndWriteJson(const QDir& aimpRoot, const SkinAssets& assets, const QDir& skinDir,
                            const QString& finalDirName, const QString& zipFileName,
                            const MeterSet& meters, QString* errorOut) {
    QString copyError;
    const bool copied = copySkinAssets(aimpRoot, assets, skinDir.filePath(QStringLiteral("single")),
                                       skinDir.filePath(QStringLiteral("stereo/left")),
                                       skinDir.filePath(QStringLiteral("stereo/right")), &copyError);
    if (!copied) {
        if (errorOut)
            *errorOut = copyError;
        return false;
    }
    return writeSkinJson(skinDir, buildSkinJson(finalDirName, assets.isStereo, zipFileName, meters), errorOut);
}

bool extractAimpZip(const QString& zipFilePath, const QDir& destDir, QString* errorOut) {
#if defined(ANALOGVU_HAS_LIBZIP) && (ANALOGVU_HAS_LIBZIP == 1)
    return ZipReader::extractAll(zipFilePath, destDir, errorOut);
#else
    (void)zipFilePath;
    (void)destDir;
    if (errorOut)
        *errorOut = QStringLiteral("Skin import is disabled because libzip was not found at build time.");
    return false;
#endif
}

bool prepareMeterSet(const QDir& aimpRoot, SkinAssets* assets, MeterSet* meters, QStringList* warnings,
                     QString* errorOut) {
    const QMap<QString, QString> fileMap = lowerNameToActualFile(aimpRoot);
    const auto iniIt = fileMap.constFind(QStringLiteral("skin.ini"));
    if (iniIt == fileMap.constEnd())
        return setError(errorOut, QStringLiteral("skin.ini not found in ZIP"));

    if (!resolveSkinAssets(fileMap, assets))
        return setError(errorOut, QStringLiteral("ZIP does not contain expected AIMP assets (0/1/2.png or L_*/R_* set)"));

    QSettings ini(aimpRoot.filePath(iniIt.value()), QSettings::IniFormat);
    *meters = parseMeterSet(ini, assets->isStereo, warnings);
    return true;
}

bool stageAndCommitSkin(const QDir& aimpRoot, const SkinAssets& assets, const MeterSet& meters,
                        const QString& baseName, const QString& zipFileName,
                        SkinImporter::ImportResult* result) {
    const QString skinsRootPath(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
                                QStringLiteral("/skins"));
    if (!QDir().mkpath(skinsRootPath))
        return setError(&result->error, QStringLiteral("Failed to create skins directory: %1").arg(skinsRootPath));
    QDir skinsRoot(skinsRootPath);
    const QString finalDirName = uniqueSkinDirName(skinsRoot, sanitizedDirName(baseName));

    // Stage the complete skin next to its final destination; rename only after
    // every asset and skin.json are committed. QTemporaryDir removes staging on
    // any early return.
    QTemporaryDir staging(skinsRoot.filePath(QStringLiteral(".import-XXXXXX")));
    if (!staging.isValid())
        return setError(&result->error, QStringLiteral("Failed to create skin staging directory"));
    const QDir skinDir(staging.path());
    if (!ensureStagingSubdirs(skinDir, &result->error))
        return false;
    if (!copyAssetsAndWriteJson(aimpRoot, assets, skinDir, finalDirName, zipFileName, meters, &result->error))
        return false;

    const QString finalPath = skinsRoot.filePath(finalDirName);
    if (!QDir().rename(staging.path(), finalPath))
        return setError(&result->error, QStringLiteral("Failed to move imported skin into place"));

    result->ok = true;
    result->skinName = finalDirName;
    result->skinDir = finalPath;
    return true;
}

} // namespace

SkinImporter::ImportResult SkinImporter::importAimpZip(const QString& zipFilePath) const {
    ImportResult result;

    const QFileInfo zipInfo(zipFilePath);
    if (!zipInfo.exists() || !zipInfo.isFile()) {
        result.error = QStringLiteral("ZIP not found: %1").arg(zipFilePath);
        return result;
    }

    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        result.error = QStringLiteral("Failed to create temp directory");
        return result;
    }

    QString zipError;
    if (!extractAimpZip(zipFilePath, QDir(tmp.path()), &zipError)) {
        result.error = zipError;
        return result;
    }

    const QDir aimpRoot = findAimpRootDir(QDir(tmp.path()));
    SkinAssets assets;
    MeterSet meters;
    if (!prepareMeterSet(aimpRoot, &assets, &meters, &result.warnings, &result.error))
        return result;

    stageAndCommitSkin(aimpRoot, assets, meters, zipInfo.completeBaseName(), zipInfo.fileName(), &result);
    return result;
}

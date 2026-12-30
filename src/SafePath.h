#pragma once

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QtGlobal>

// Rejects absolute paths, Windows drive/ADS-like names, backslash separators
// and any parent-directory component.
inline bool isSafeRelativeAssetPath(const QString& rel) {
    if (rel.isEmpty() || rel.contains(QLatin1Char('\\')) || rel.contains(QLatin1Char(':')))
        return false;
    if (QDir::isAbsolutePath(rel))
        return false;
    const QString cleaned = QDir::cleanPath(rel);
    if (cleaned.isEmpty() || cleaned == QLatin1String("."))
        return false;
    if (cleaned == QLatin1String("..") || cleaned.startsWith(QLatin1String("../")) ||
        cleaned.contains(QLatin1String("/../")))
        return false;
    return true;
}

// Lexical containment is not enough once symlinks exist inside the skin
// directory: verify the canonical target still lives under the base.
inline bool canonicalTargetUnderBase(const QString& baseAbs, const QFileInfo& candidateInfo) {
    if (!candidateInfo.exists() && !candidateInfo.isSymLink())
        return true;
    const QString baseCanonical = QFileInfo(baseAbs).canonicalFilePath();
    const QString targetCanonical = candidateInfo.canonicalFilePath();
    if (baseCanonical.isEmpty() || targetCanonical.isEmpty())
        return false;
    const QString canonicalPrefix =
        baseCanonical.endsWith(QLatin1Char('/')) ? baseCanonical : baseCanonical + QLatin1Char('/');
    return targetCanonical == baseCanonical || targetCanonical.startsWith(canonicalPrefix);
}

// Joins rel under baseDir and verifies the cleaned result stays inside baseDir.
inline bool resolvePathUnderDir(const QDir& baseDir, const QString& relPath, QString* absOut) {
    if (!isSafeRelativeAssetPath(relPath))
        return false;
    const QString baseAbs = QDir::cleanPath(baseDir.absolutePath());
    const QString candidate = QDir::cleanPath(baseDir.absoluteFilePath(relPath));
    const QString prefix = baseAbs.endsWith(QLatin1Char('/')) ? baseAbs : baseAbs + QLatin1Char('/');
    if (!candidate.startsWith(prefix))
        return false;
    if (!canonicalTargetUnderBase(baseAbs, QFileInfo(candidate)))
        return false;
    if (absOut)
        *absOut = candidate;
    return true;
}

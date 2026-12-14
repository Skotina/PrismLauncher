// SPDX-License-Identifier: GPL-3.0-only
/*
 *  Prism Launcher - Minecraft Launcher
 *  Copyright (C) 2026 Prism Launcher Contributors
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, version 3.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "ResourceCache.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "Application.h"
#include "FileSystem.h"
#include "settings/SettingsObject.h"

namespace {
// Relative to the launcher's data directory, which the launcher sets as its working directory.
const QString s_cacheFolder = QStringLiteral("cache/Mods");
const QString s_metadataSuffix = QStringLiteral(".json");
const QString s_temporarySuffix = QStringLiteral(".tmp");
// Entries are spread over a two-level fan-out ("cache/Mods/ab/<key>") so that the cache stays
// fast to enumerate even when it holds many thousands of files.
const int s_shardLength = 2;

QString metadataPath(const QString& cachePath)
{
    return cachePath + s_metadataSuffix;
}

/*!
 * Creates a hard link at destinationPath pointing at sourcePath.
 *
 * Hard links are used instead of copying, so that the same resource is stored only once on disk,
 * no matter how many instances use it. This fails (and the caller falls back to copying) when the
 * two paths are on different volumes or on a filesystem without hard link support.
 */
bool createHardLink(const QString& sourcePath, const QString& destinationPath)
{
#if defined(Q_OS_WIN)
    return CreateHardLinkW(reinterpret_cast<LPCWSTR>(destinationPath.utf16()),
                           reinterpret_cast<LPCWSTR>(sourcePath.utf16()), nullptr) != 0;
#else
    const QByteArray source = QFile::encodeName(sourcePath);
    const QByteArray destination = QFile::encodeName(destinationPath);
    return ::link(source.constData(), destination.constData()) == 0;
#endif
}
}  // namespace

QString ResourceCache::folder()
{
    return QDir(s_cacheFolder).absolutePath();
}

bool ResourceCache::isEnabled()
{
    return APPLICATION->settings()->get("CacheDownloads").toBool();
}

QString ResourceCache::pathFor(const QString& url)
{
    const QString normalized = url.trimmed();
    if (normalized.isEmpty()) {
        return {};
    }

    const QString key = QString::fromLatin1(QCryptographicHash::hash(normalized.toUtf8(), QCryptographicHash::Sha1).toHex());
    const QString shard = key.left(s_shardLength);
    return FS::PathCombine(folder(), shard, key);
}

bool ResourceCache::isUsable(const QString& cachePath, const QString& hashType, const QString& hash)
{
    const QFileInfo cachedFile(cachePath);
    if (!cachedFile.isFile() || cachedFile.size() == 0) {
        return false;
    }

    QFile metadataFile(metadataPath(cachePath));
    if (!metadataFile.open(QIODevice::ReadOnly)) {
        return false;
    }
    const auto metadata = QJsonDocument::fromJson(metadataFile.readAll()).object();
    if (metadata.isEmpty()) {
        return false;
    }

    if (metadata.value(QStringLiteral("size")).toVariant().toLongLong() != cachedFile.size()) {
        return false;
    }

    if (!hash.isEmpty()) {
        const QString storedHash = metadata.value(QStringLiteral("hash")).toString();
        if (storedHash.isEmpty() || storedHash.compare(hash, Qt::CaseInsensitive) != 0) {
            return false;
        }

        const QString storedHashType = metadata.value(QStringLiteral("hashType")).toString();
        if (!hashType.isEmpty() && !storedHashType.isEmpty() && storedHashType.compare(hashType, Qt::CaseInsensitive) != 0) {
            return false;
        }
    }

    return true;
}

bool ResourceCache::store(const QString& cachePath, const QString& sourceFilePath, const QString& url, const QString& hashType, const QString& hash)
{
    if (cachePath.isEmpty() || !QFileInfo::exists(sourceFilePath)) {
        return false;
    }

    const QFileInfo cacheInfo(cachePath);
    if (!FS::ensureFolderPathExists(cacheInfo.absolutePath())) {
        qWarning() << "Failed to create the resource cache folder:" << cacheInfo.absolutePath();
        return false;
    }

    // Prefer a hard link, so the downloaded file is not duplicated on disk. Fall back to a
    // regular copy when linking is not possible (different volume, unsupported filesystem).
    QFile::remove(cachePath);
    if (createHardLink(sourceFilePath, cachePath)) {
        qDebug() << "Hard-linked downloaded resource" << sourceFilePath << "as" << cachePath;
    } else {
        // Copy to a temporary file first, so an interrupted copy can never leave a truncated
        // file in the cache.
        const QString temporaryPath = cachePath + s_temporarySuffix;
        QFile::remove(temporaryPath);
        if (!QFile::copy(sourceFilePath, temporaryPath)) {
            qWarning() << "Failed to cache" << sourceFilePath << "as" << temporaryPath;
            return false;
        }
        QFile::remove(cachePath);
        if (!QFile::rename(temporaryPath, cachePath)) {
            qWarning() << "Failed to move the cached copy of" << sourceFilePath << "to" << cachePath;
            QFile::remove(temporaryPath);
            return false;
        }
    }

    QJsonObject metadata;
    metadata.insert(QStringLiteral("url"), url);
    metadata.insert(QStringLiteral("hashType"), hashType);
    metadata.insert(QStringLiteral("hash"), hash);
    metadata.insert(QStringLiteral("size"), QJsonValue(double(QFileInfo(cachePath).size())));
    metadata.insert(QStringLiteral("storedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));

    const QString metadataTemporaryPath = metadataPath(cachePath) + s_temporarySuffix;
    QFile metadataFile(metadataTemporaryPath);
    if (metadataFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        metadataFile.write(QJsonDocument(metadata).toJson(QJsonDocument::Compact));
        metadataFile.close();

        QFile::remove(metadataPath(cachePath));
        if (!QFile::rename(metadataTemporaryPath, metadataPath(cachePath))) {
            qWarning() << "Failed to store the cache metadata for" << cachePath;
            QFile::remove(metadataTemporaryPath);
        }
    } else {
        qWarning() << "Failed to store the cache metadata for" << cachePath;
    }

    qDebug() << "Cached downloaded resource" << url << "as" << cachePath;
    return true;
}

void ResourceCache::remove(const QString& cachePath)
{
    if (cachePath.isEmpty()) {
        return;
    }

    QFile::remove(cachePath);
    QFile::remove(metadataPath(cachePath));
}

QString ResourceCache::algorithmName(QCryptographicHash::Algorithm algorithm)
{
    switch (algorithm) {
        case QCryptographicHash::Md4:
            return QStringLiteral("md4");
        case QCryptographicHash::Md5:
            return QStringLiteral("md5");
        case QCryptographicHash::Sha1:
            return QStringLiteral("sha1");
        case QCryptographicHash::Sha224:
            return QStringLiteral("sha224");
        case QCryptographicHash::Sha256:
            return QStringLiteral("sha256");
        case QCryptographicHash::Sha384:
            return QStringLiteral("sha384");
        case QCryptographicHash::Sha512:
            return QStringLiteral("sha512");
        default:
            return {};
    }
}

bool ResourceCache::tryRestore(const QString& url, const QString& destinationPath, const QString& hashType, const QString& hash)
{
    if (!isEnabled()) {
        return false;
    }

    const QString cachePath = pathFor(url);
    if (cachePath.isEmpty()) {
        return false;
    }

    if (!isUsable(cachePath, hashType, hash)) {
        // Drop stale entries so the fresh download can replace them.
        if (QFileInfo::exists(cachePath)) {
            remove(cachePath);
        }
        return false;
    }

    if (!restore(cachePath, destinationPath)) {
        qWarning() << "Failed to restore" << url << "from the cache to" << destinationPath;
        return false;
    }

    qDebug() << "Using cached copy of" << url << "for" << destinationPath;
    return true;
}

bool ResourceCache::restore(const QString& cachePath, const QString& destinationPath)
{
    if (cachePath.isEmpty() || destinationPath.isEmpty()) {
        return false;
    }

    if (!FS::ensureFolderPathExists(QFileInfo(destinationPath).absolutePath())) {
        qWarning() << "Failed to create the folder for" << destinationPath;
        return false;
    }

    QFile::remove(destinationPath);

    // Hard link the cached file instead of copying it, so that the same resource occupies disk
    // space only once even when several instances use it.
    if (createHardLink(cachePath, destinationPath)) {
        return true;
    }

    qDebug() << "Falling back to copying" << cachePath << "to" << destinationPath;
    return QFile::copy(cachePath, destinationPath);
}

bool ResourceCache::storeDownloaded(const QString& url, const QString& sourceFilePath, const QString& hashType, const QString& hash)
{
    if (!isEnabled()) {
        return false;
    }

    const QString cachePath = pathFor(url);
    if (cachePath.isEmpty()) {
        return false;
    }

    return store(cachePath, sourceFilePath, url, hashType, hash);
}

qint64 ResourceCache::totalSize()
{
    qint64 total = 0;
    const QDir cacheDir(folder());
    if (!cacheDir.exists()) {
        return total;
    }

    QDirIterator it(cacheDir.absolutePath(), QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo info = it.fileInfo();
        if (info.suffix().compare(QStringLiteral("json"), Qt::CaseInsensitive) == 0) {
            continue;
        }
        total += info.size();
    }
    return total;
}

int ResourceCache::fileCount()
{
    int count = 0;
    const QDir cacheDir(folder());
    if (!cacheDir.exists()) {
        return count;
    }

    QDirIterator it(cacheDir.absolutePath(), QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        if (it.fileInfo().suffix().compare(QStringLiteral("json"), Qt::CaseInsensitive) == 0) {
            continue;
        }
        count++;
    }
    return count;
}

bool ResourceCache::clear()
{
    const QDir cacheDir(folder());
    if (!cacheDir.exists()) {
        return true;
    }

    return FS::deletePath(cacheDir.absolutePath());
}

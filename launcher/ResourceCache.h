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

#pragma once

#include <QCryptographicHash>
#include <QString>

/*!
 * Cache of files downloaded from resource providers (mods, resource packs, shader packs, data packs...).
 *
 * Entries are keyed by the download URL, because most providers use immutable URLs
 * (the version/file id is part of the URL) and some of them do not provide a checksum at all.
 * When a checksum is known it is stored next to the cached file and checked when the entry is
 * reused, so content that changed behind the same URL is not served from the cache forever.
 *
 * The cache lives in "cache/Mods" inside the launcher's data directory and is never cleaned up
 * automatically; it can be cleared from the launcher's settings.
 */
namespace ResourceCache {

/*! Absolute path of the cache folder (may not exist yet). */
QString folder();

/*! Whether caching of downloaded resources is enabled in the launcher settings. */
bool isEnabled();

/*! Path the given download URL is cached at, or an empty string for an empty URL. */
QString pathFor(const QString& url);

/*!
 * Whether the cached file can be used instead of downloading it again.
 * The checksum, when known, has to match the one stored with the cached file.
 */
bool isUsable(const QString& cachePath, const QString& hashType, const QString& hash);

/*!
 * Copies the given file into the cache and stores its metadata next to it.
 * Returns false (and logs a warning) if the file could not be cached.
 */
bool store(const QString& cachePath, const QString& sourceFilePath, const QString& url, const QString& hashType, const QString& hash);

/*! Removes a single cache entry, including its metadata. */
void remove(const QString& cachePath);

/*! Name of the given hash algorithm as it is used by resource providers (e.g. "sha1"). */
QString algorithmName(QCryptographicHash::Algorithm algorithm);

/*!
 * Copies a usable cached copy of the given URL to the given destination.
 * Returns false if there is no usable cached copy, so the caller has to download the file.
 */
bool tryRestore(const QString& url, const QString& destinationPath, const QString& hashType, const QString& hash);

/*!
 * Places the cached file at the destination, using a hard link when the filesystem allows it
 * (so no additional disk space is used) and falling back to a regular copy otherwise.
 */
bool restore(const QString& cachePath, const QString& destinationPath);

/*! Stores a file that was just downloaded from the given URL in the cache. */
bool storeDownloaded(const QString& url, const QString& sourceFilePath, const QString& hashType, const QString& hash);

/*! Total size of the cached files, in bytes. */
qint64 totalSize();

/*! Number of cached files. */
int fileCount();

/*! Removes all cached files. Returns false if the content could not be fully removed. */
bool clear();

}  // namespace ResourceCache

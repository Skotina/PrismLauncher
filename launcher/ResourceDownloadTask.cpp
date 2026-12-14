// SPDX-License-Identifier: GPL-3.0-only
/*
 *  Prism Launcher - Minecraft Launcher
 *  Copyright (c) 2022-2023 flowln <flowlnlnln@gmail.com>
 *  Copyright (C) 2022 Sefa Eyeoglu <contact@scrumplex.net>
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

#include "ResourceDownloadTask.h"

#include <utility>

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include "Application.h"

#include "FileSystem.h"
#include "minecraft/MinecraftInstance.h"
#include "minecraft/PackProfile.h"
#include "minecraft/mod/ResourceFolderModel.h"

#include "minecraft/mod/ShaderPackFolderModel.h"
#include "modplatform/ModIndex.h"
#include "modplatform/helpers/HashUtils.h"
#include "net/ApiRequest.h"
#include "net/ChecksumValidator.h"
#include "tasks/Task.h"

#include "ResourceCache.h"

namespace {
/*! Copies a previously cached resource to its destination, so no download is needed. */
class CacheCopyTask : public Task {
   public:
    CacheCopyTask(QString source, QString destination) : m_source(std::move(source)), m_destination(std::move(destination)) {}

    void executeTask() override
    {
        if (ResourceCache::restore(m_source, m_destination)) {
            emitSucceeded();
            return;
        }
        emitFailed(tr("Failed to copy the cached file '%1' to '%2'").arg(m_source, m_destination));
    }

   private:
    QString m_source;
    QString m_destination;
};
}  // namespace

namespace {
Net::ModrinthDownloadMeta createModrinthMeta(MinecraftInstance* instance, QString reason, QString dependentOn)
{
    auto* profile = instance->getPackProfile();
    if (!profile) {
        return {};
    }

    auto loaders = profile->getModLoaders();

    return { .reason = std::move(reason),
             .gameVersion = profile->getComponentVersion("net.minecraft"),
             .loader = !loaders.isEmpty() ? std::ranges::min_element(loaders)->toString() : "",
             .dependentOn = std::move(dependentOn) };
}
}  // namespace

ResourceDownloadTask::ResourceDownloadTask(ModPlatform::IndexedPack::Ptr pack,
                                           ModPlatform::IndexedVersion version,
                                           ResourceFolderModel* packs,
                                           bool isIndexed,
                                           QString downloadReason,
                                           QString dependentOn)
    : m_pack(std::move(pack)), m_pack_version(std::move(version)), m_pack_model(packs)
{
    if (isIndexed) {
        m_update_task.reset(new LocalResourceUpdateTask(m_pack_model->indexDir(), *m_pack, m_pack_version));
        connect(m_update_task.get(), &LocalResourceUpdateTask::hasOldResource, this, &ResourceDownloadTask::hasOldResource);

        addTask(m_update_task);
    }

    const QString destinationPath = m_pack_model->dir().absoluteFilePath(getFilename());

    // Serve the resource from the cache when possible. This is what makes reinstalling a mod
    // (or installing it into another instance) not require downloading it again.
    if (ResourceCache::isEnabled()) {
        m_cachePath = ResourceCache::pathFor(m_pack_version.downloadUrl);
    }
    if (!m_cachePath.isEmpty()) {
        if (ResourceCache::isUsable(m_cachePath, m_pack_version.hashType, m_pack_version.hash)) {
            qDebug() << "Using cached copy of" << m_pack_version.fileName << "from" << m_cachePath;

            auto copyTask = makeShared<CacheCopyTask>(m_cachePath, destinationPath);
            connect(copyTask.get(), &Task::succeeded, this, &ResourceDownloadTask::downloadSucceeded);
            connect(copyTask.get(), &Task::failed, this, &ResourceDownloadTask::downloadFailed);
            addTask(copyTask);
            return;
        }

        // The cached copy is stale, incomplete or has a different checksum; drop it so that the
        // fresh download replaces it.
        if (QFileInfo::exists(m_cachePath)) {
            qDebug() << "Discarding stale cached copy of" << m_pack_version.fileName;
            ResourceCache::remove(m_cachePath);
        }
    }

    m_filesNetJob.reset(new NetJob(tr("Resource download"), APPLICATION->network()));
    m_filesNetJob->setStatus(tr("Downloading resource:\n%1").arg(m_pack_version.downloadUrl));

    auto action = Net::ApiRequest::makeFile(m_pack_version.downloadUrl, destinationPath, Net::Request::Option::NoOptions,
                                            createModrinthMeta(m_pack_model->instance(), std::move(downloadReason), std::move(dependentOn)));
    if (!m_pack_version.hashType.isEmpty() && !m_pack_version.hash.isEmpty()) {
        switch (Hashing::algorithmFromString(m_pack_version.hashType)) {
            case Hashing::Algorithm::Md4:
                action->addValidator(new Net::ChecksumValidator(QCryptographicHash::Algorithm::Md4, m_pack_version.hash));
                break;
            case Hashing::Algorithm::Md5:
                action->addValidator(new Net::ChecksumValidator(QCryptographicHash::Algorithm::Md5, m_pack_version.hash));
                break;
            case Hashing::Algorithm::Sha1:
                action->addValidator(new Net::ChecksumValidator(QCryptographicHash::Algorithm::Sha1, m_pack_version.hash));
                break;
            case Hashing::Algorithm::Sha256:
                action->addValidator(new Net::ChecksumValidator(QCryptographicHash::Algorithm::Sha256, m_pack_version.hash));
                break;
            case Hashing::Algorithm::Sha512:
                action->addValidator(new Net::ChecksumValidator(QCryptographicHash::Algorithm::Sha512, m_pack_version.hash));
                break;
            default:
                break;
        }
    }
    m_filesNetJob->addNetAction(action);
    connect(m_filesNetJob.get(), &NetJob::succeeded, this, &ResourceDownloadTask::downloadSucceeded);
    connect(m_filesNetJob.get(), &NetJob::progress, this, &ResourceDownloadTask::downloadProgressChanged);
    connect(m_filesNetJob.get(), &NetJob::stepProgress, this, &ResourceDownloadTask::propagateStepProgress);
    connect(m_filesNetJob.get(), &NetJob::failed, this, &ResourceDownloadTask::downloadFailed);

    addTask(m_filesNetJob);
}

void ResourceDownloadTask::downloadSucceeded()
{
    m_filesNetJob.reset();

    if (!m_cachePath.isEmpty()) {
        ResourceCache::store(m_cachePath, m_pack_model->dir().absoluteFilePath(getFilename()), m_pack_version.downloadUrl,
                             m_pack_version.hashType, m_pack_version.hash);
    }

    auto oldName = std::get<0>(to_delete);
    auto oldFilename = std::get<1>(to_delete);

    if (oldName.isEmpty() || oldFilename == m_pack_version.fileName) {
        return;
    }

    m_pack_model->uninstallResource(oldFilename, true);

    // also rename the shader config file
    if (dynamic_cast<ShaderPackFolderModel*>(m_pack_model) != nullptr) {
        QFileInfo oldConfig(m_pack_model->dir(), oldFilename + ".txt");
        QFileInfo newConfig(m_pack_model->dir(), getFilename() + ".txt");

        if (oldConfig.exists() && !newConfig.exists()) {
            bool success = FS::move(oldConfig.filePath(), newConfig.filePath());

            if (!success) {
                emit logWarning(tr("Failed to rename shader config from '%1' to '%2'").arg(oldConfig.fileName(), newConfig.fileName()));
            }
        }
    }
}

void ResourceDownloadTask::downloadFailed(QString reason)
{
    m_filesNetJob.reset();
    emitFailed(std::move(reason));
}

void ResourceDownloadTask::downloadProgressChanged(qint64 current, qint64 total)
{
    emit progress(current, total);
}

// This indirection is done so that we don't delete a mod before being sure it was
// downloaded successfully!
void ResourceDownloadTask::hasOldResource(const QString& name, const QString& filename)
{
    to_delete = { name, filename };
}

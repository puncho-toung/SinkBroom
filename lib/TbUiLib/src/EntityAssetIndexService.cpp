/*
 Copyright (C) 2026 TrenchBroom contributors

 This file is part of TrenchBroom.

 TrenchBroom is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 TrenchBroom is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with TrenchBroom. If not, see <http://www.gnu.org/licenses/>.
 */

#include <QCoreApplication>
#include <QMetaObject>
#include <QPointer>
#include <QRunnable>
#include <QThreadPool>

#include "ui/EntityAssetIndexService.h"

#include "base/Logger.h"
#include "mdl/EnvironmentConfig.h"
#include "mdl/GameConfig.h"
#include "mdl/GameFileSystem.h"
#include "ui/EntityEditorRegistry.h"

#include <utility>

namespace tb::ui
{
namespace
{

class AssetIndexRunnable : public QRunnable
{
private:
  QPointer<EntityAssetIndexService> m_service;
  uint64_t m_generation;
  mdl::EnvironmentConfig m_envConfig;
  mdl::GameConfig m_gameConfig;
  std::filesystem::path m_gamePath;
  std::vector<std::filesystem::path> m_enabledMods;
  std::vector<std::string> m_materialNames;
  std::shared_ptr<mdl::AssetIndexProgress> m_progress;

public:
  AssetIndexRunnable(
    QPointer<EntityAssetIndexService> service,
    const uint64_t generation,
    mdl::EnvironmentConfig envConfig,
    mdl::GameConfig gameConfig,
    std::filesystem::path gamePath,
    std::vector<std::filesystem::path> enabledMods,
    std::vector<std::string> materialNames,
    std::shared_ptr<mdl::AssetIndexProgress> progress)
    : m_service{std::move(service)}
    , m_generation{generation}
    , m_envConfig{std::move(envConfig)}
    , m_gameConfig{std::move(gameConfig)}
    , m_gamePath{std::move(gamePath)}
    , m_enabledMods{std::move(enabledMods)}
    , m_materialNames{std::move(materialNames)}
    , m_progress{std::move(progress)}
  {
    setAutoDelete(true);
  }

  void run() override
  {
    if (!m_progress || m_progress->cancelled.load())
    {
      return;
    }

    auto nullLogger = NullLogger{};
    auto gfs = mdl::GameFileSystem{};
    if (!m_gamePath.empty())
    {
      gfs.initialize(m_envConfig, m_gameConfig, m_gamePath, m_enabledMods, nullLogger);
    }

    if (m_progress->cancelled.load())
    {
      return;
    }

    const auto materialCount = m_materialNames.size();
    auto options = mdl::AssetIndexOptions{
      .materialNames = std::move(m_materialNames),
      .extraSpawnClasses = {},
    };
    auto result = std::make_shared<const mdl::EntityAssetIndex>(
      mdl::buildEntityAssetIndex(gfs, options, m_progress.get()));

    if (m_progress->cancelled.load(std::memory_order_acquire))
    {
      return;
    }
    auto* app = QCoreApplication::instance();
    if (!app)
    {
      return;
    }

    const auto gen = m_generation;
    auto cacheKey = AssetIndexCacheKey{m_gamePath, m_enabledMods, materialCount};
    QMetaObject::invokeMethod(
      app,
      [service = std::move(m_service),
       gen,
       cacheKey = std::move(cacheKey),
       result = std::move(result),
       progress = std::move(m_progress)]() mutable {
        const bool cancelled =
          !progress || progress->cancelled.load(std::memory_order_acquire);
        if (!cancelled && result)
        {
          EntityEditorRegistry::instance().storeCachedAssetIndex(cacheKey, result);
        }
        if (service && !cancelled)
        {
          service->handleIndexBuilt(
            gen, cacheKey.gamePath, cacheKey.enabledMods, std::move(result));
        }
      },
      Qt::QueuedConnection);
  }
};

} // namespace

EntityAssetIndexService::EntityAssetIndexService(QObject* parent)
  : QObject{parent}
{
}

EntityAssetIndexService::~EntityAssetIndexService()
{
  // Never block the GUI thread with waitForDone(); the app-lifetime worker pool on
  // EntityEditorRegistry drains cleanly during AppController shutdown.
  cancel();
}

void EntityAssetIndexService::requestIndex(
  const mdl::EnvironmentConfig& environmentConfig,
  const mdl::GameConfig& gameConfig,
  const std::filesystem::path& gamePath,
  const std::vector<std::filesystem::path>& enabledMods,
  std::vector<std::string> materialNames,
  const bool forceRefresh)
{
  const auto key = AssetIndexCacheKey{gamePath, enabledMods, materialNames.size()};
  if (!forceRefresh && m_indexing && m_activeKey && *m_activeKey == key)
  {
    return;
  }

  cancel();

  if (forceRefresh)
  {
    EntityEditorRegistry::instance().evictCachedAssetIndex(key);
  }
  else
  {
    if (auto cached = EntityEditorRegistry::instance().cachedAssetIndex(key))
    {
      m_indexing = false;
      m_activeKey.reset();
      m_index = cached;
      emit indexReady(std::move(cached));
      return;
    }
  }

  ++m_generation;
  m_indexing = true;
  m_activeKey = key;
  m_activeProgress = std::make_shared<mdl::AssetIndexProgress>();
  emit indexingStarted();

  auto* runnable = new AssetIndexRunnable{
    QPointer<EntityAssetIndexService>{this},
    m_generation,
    environmentConfig,
    gameConfig,
    gamePath,
    enabledMods,
    std::move(materialNames),
    m_activeProgress};
  auto& registry = EntityEditorRegistry::instance();
  registry.trackAssetIndexProgress(m_activeProgress);
  registry.workerPool().start(runnable);
}

void EntityAssetIndexService::cancel()
{
  ++m_generation;
  if (m_activeProgress)
  {
    m_activeProgress->cancelled.store(true, std::memory_order_release);
    m_activeProgress.reset();
  }
  m_activeKey.reset();
  m_indexing = false;
}

bool EntityAssetIndexService::isIndexing() const
{
  return m_indexing;
}

std::shared_ptr<const mdl::EntityAssetIndex> EntityAssetIndexService::currentIndex() const
{
  return m_index;
}

void EntityAssetIndexService::handleIndexBuilt(
  const uint64_t generation,
  const std::filesystem::path& gamePath,
  const std::vector<std::filesystem::path>& enabledMods,
  std::shared_ptr<const mdl::EntityAssetIndex> index)
{
  if (generation != m_generation)
  {
    return;
  }
  const auto key =
    m_activeKey.value_or(AssetIndexCacheKey{gamePath, enabledMods, 0u});
  m_indexing = false;
  m_activeKey.reset();
  m_index = index;
  if (index)
  {
    EntityEditorRegistry::instance().storeCachedAssetIndex(key, index);
  }
  emit indexReady(std::move(index));
}

} // namespace tb::ui

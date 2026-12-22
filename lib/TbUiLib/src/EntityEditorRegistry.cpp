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

#include <QThread>
#include <QThreadPool>

#include <algorithm>
#include <utility>

#include "mdl/EntityAssetIndex.h"
#include "ui/EntityEditorRegistry.h"
#include "ui/EntityEditorWindow.h"

namespace tb::ui
{

EntityEditorRegistry::EntityEditorRegistry() = default;

EntityEditorRegistry::~EntityEditorRegistry()
{
  doShutdownWorkerPool();
}

EntityEditorRegistry& EntityEditorRegistry::instance()
{
  static auto registry = EntityEditorRegistry{};
  return registry;
}

void EntityEditorRegistry::shutdownWorkerPool()
{
  instance().doShutdownWorkerPool();
}

QThreadPool& EntityEditorRegistry::workerPool()
{
  if (!m_workerPool)
  {
    m_workerPool = std::make_unique<QThreadPool>();
    m_workerPool->setMaxThreadCount(1);
    m_workerPool->setThreadPriority(QThread::LowPriority);
  }
  return *m_workerPool;
}

void EntityEditorRegistry::trackAssetIndexProgress(
  const std::shared_ptr<mdl::AssetIndexProgress>& progress)
{
  std::erase_if(m_activeProgresses, [](const auto& wp) { return wp.expired(); });
  if (progress)
  {
    m_activeProgresses.emplace_back(progress);
  }
}

void EntityEditorRegistry::doShutdownWorkerPool()
{
  for (const auto& wp : m_activeProgresses)
  {
    if (auto sp = wp.lock())
    {
      sp->cancelled.store(true);
    }
  }
  m_activeProgresses.clear();

  if (m_workerPool)
  {
    m_workerPool->clear();
    m_workerPool->waitForDone();
    m_workerPool.reset();
  }
}

void EntityEditorRegistry::registerWindow(EntityEditorWindow* window)
{
  if (!window)
  {
    return;
  }
  std::erase_if(m_windows, [](const auto& ptr) { return ptr.isNull(); });
  if (
    std::ranges::find_if(
      m_windows, [window](const auto& ptr) { return ptr.data() == window; })
    == m_windows.end())
  {
    m_windows.emplace_back(window);
  }
}

void EntityEditorRegistry::unregisterWindow(const EntityEditorWindow* window)
{
  std::erase_if(m_windows, [window](const auto& ptr) {
    return ptr.isNull() || ptr.data() == window;
  });
}

EntityEditorWindow* EntityEditorRegistry::windowForDocument(
  const MapDocument* document) const
{
  for (const auto& ptr : m_windows)
  {
    if (ptr && !ptr->isClosing() && (!document || &ptr->document() == document))
    {
      return ptr.data();
    }
  }
  return nullptr;
}

std::vector<EntityEditorWindow*> EntityEditorRegistry::windowsForDocument(
  const MapDocument* document) const
{
  auto result = std::vector<EntityEditorWindow*>{};
  for (const auto& ptr : m_windows)
  {
    if (ptr && (!document || &ptr->document() == document))
    {
      result.push_back(ptr.data());
    }
  }
  return result;
}

std::shared_ptr<const mdl::EntityAssetIndex> EntityEditorRegistry::cachedAssetIndex(
  const AssetIndexCacheKey& key) const
{
  for (const auto& entry : m_assetIndexCache)
  {
    if (entry.key == key)
    {
      return entry.index;
    }
  }
  return nullptr;
}

void EntityEditorRegistry::storeCachedAssetIndex(
  const AssetIndexCacheKey& key, std::shared_ptr<const mdl::EntityAssetIndex> index)
{
  for (auto& entry : m_assetIndexCache)
  {
    if (entry.key == key)
    {
      entry.index = std::move(index);
      return;
    }
  }
  if (m_assetIndexCache.size() >= 4u)
  {
    m_assetIndexCache.erase(m_assetIndexCache.begin());
  }
  m_assetIndexCache.push_back(CacheEntry{key, std::move(index)});
}

void EntityEditorRegistry::evictCachedAssetIndex(const AssetIndexCacheKey& key)
{
  std::erase_if(m_assetIndexCache, [&](const auto& entry) { return entry.key == key; });
}

void EntityEditorRegistry::clearAssetIndexCache()
{
  m_assetIndexCache.clear();
}

} // namespace tb::ui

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

#pragma once

#include <QPointer>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <vector>

class QThreadPool;

namespace tb::mdl
{
struct AssetIndexProgress;
class EntityAssetIndex;
} // namespace tb::mdl

namespace tb::ui
{
class EntityEditorWindow;
class MapDocument;

struct AssetIndexCacheKey
{
  std::filesystem::path gamePath;
  std::vector<std::filesystem::path> enabledMods;
  size_t materialCount = 0;

  bool operator==(const AssetIndexCacheKey&) const = default;
};

/**
 * Tracks open standalone EntityEditorWindow instances per MapDocument, owns the
 * app-lifetime 1-thread asset indexing worker pool, and caches the latest built
 * EntityAssetIndex per (gamePath, enabledMods).
 */
class EntityEditorRegistry
{
private:
  struct CacheEntry
  {
    AssetIndexCacheKey key;
    std::shared_ptr<const mdl::EntityAssetIndex> index;
  };

  std::vector<QPointer<EntityEditorWindow>> m_windows;
  std::vector<CacheEntry> m_assetIndexCache;
  std::unique_ptr<QThreadPool> m_workerPool;
  std::vector<std::weak_ptr<mdl::AssetIndexProgress>> m_activeProgresses;

public:
  EntityEditorRegistry();
  ~EntityEditorRegistry();

  static EntityEditorRegistry& instance();
  static void shutdownWorkerPool();

  QThreadPool& workerPool();
  void trackAssetIndexProgress(const std::shared_ptr<mdl::AssetIndexProgress>& progress);

  void registerWindow(EntityEditorWindow* window);
  void unregisterWindow(const EntityEditorWindow* window);

  EntityEditorWindow* windowForDocument(const MapDocument* document) const;
  std::vector<EntityEditorWindow*> windowsForDocument(const MapDocument* document) const;

  std::shared_ptr<const mdl::EntityAssetIndex> cachedAssetIndex(
    const AssetIndexCacheKey& key) const;
  void storeCachedAssetIndex(
    const AssetIndexCacheKey& key, std::shared_ptr<const mdl::EntityAssetIndex> index);
  void evictCachedAssetIndex(const AssetIndexCacheKey& key);
  void clearAssetIndexCache();

private:
  void doShutdownWorkerPool();
};

} // namespace tb::ui

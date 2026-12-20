/*
 Copyright (C) 2025 Kristian Duske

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

#include "mdl/Map.h"

#include "gl/MaterialManager.h"
#include "gl/ResourceManager.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EntityDefinitionManager.h"
#include "mdl/EntityNode.h"
#include "mdl/GroupNode.h"
#include "mdl/HotspotFitter.h"
#include "mdl/LayerNode.h"
#include "mdl/MapFileSerializer.h"
#include "mdl/PatchNode.h"
#include "mdl/TagManager.h"
#include "mdl/WorldNode.h"

#include "kd/overload.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tb::mdl
{
struct EntityDefinitionFileSpec;
struct GameConfig;

void updateGameFileSystem(
  GameFileSystem& fs,
  const EnvironmentConfig& environmentConfig,
  const GameInfo& gameInfo,
  const std::filesystem::path& gamePath,
  const std::vector<std::filesystem::path>& searchPaths,
  Logger& logger);

struct Map::AsyncSaveState
{
  enum class Kind
  {
    PrimarySave,
    SaveTo,
    Autosave,
  };

  struct PendingJob
  {
    Kind kind = Kind::PrimarySave;
    std::filesystem::path path;
    size_t maxBackups = 50u;
    size_t savedModificationCount = 0u;
    std::chrono::steady_clock::time_point startTime{};
    SerializedMapSnapshot snapshot;
  };

  struct CompletedJob
  {
    Kind kind = Kind::PrimarySave;
    std::filesystem::path path;
    size_t savedModificationCount = 0u;
    std::chrono::milliseconds elapsedMs{0};
    Result<void> result = kdl::void_success;
    std::vector<std::string> debugLogs;
    std::string infoLog;
    std::string errorLog;
  };

  std::mutex mutex;
  std::condition_variable cv;
  std::condition_variable idleCv;
  std::thread workerThread;
  std::atomic<std::thread::id> workerThreadId{std::thread::id{}};
  bool stopping = false;
  bool inFlight = false;
  std::deque<PendingJob> pendingQueue;
  std::deque<CompletedJob> completedQueue;
  std::function<void()> onCompletedCallback;
  SaveWriterFn testWriter;

  ~AsyncSaveState() { stop(); }

  void ensureStartedLocked()
  {
    if (!workerThread.joinable())
    {
      stopping = false;
      workerThread = std::thread([this]() { workerLoop(); });
    }
  }

  void stop()
  {
    {
      auto lock = std::unique_lock{mutex};
      onCompletedCallback = {};
      if (!workerThread.joinable())
      {
        return;
      }
      stopping = true;
    }
    cv.notify_all();
    workerThread.join();
  }

  void workerLoop();
};

struct Map::HotspotDragCache
{
  struct Entry
  {
    uint64_t baseId = 0u;
    std::vector<std::optional<HotspotFittedFaceRecord>> baseRecords;
    uint64_t latestId = 0u;
    std::vector<std::optional<HotspotFittedFaceRecord>> latestRecords;
  };
  mutable std::mutex mutex;
  std::unordered_map<const BrushNode*, Entry> entries;
  std::unordered_set<BrushNode*> editedBrushes;
};

namespace map_detail
{
std::vector<std::filesystem::path> searchPaths(const WorldNode& worldNode);

std::unique_ptr<GameFileSystem> createGameFileSystem(
  const EnvironmentConfig& environmentConfig,
  const GameInfo& gameInfo,
  const std::filesystem::path& gamePath,
  const std::vector<std::filesystem::path>& searchPaths,
  Logger& logger);

template <typename Resource>
inline auto makeCreateResource(gl::ResourceManager& resourceManager)
{
  return [&](auto resourceLoader) {
    auto resource = std::make_shared<Resource>(std::move(resourceLoader));
    resourceManager.addResource(resource);
    return resource;
  };
}

std::unique_ptr<EntityNameIndex> makeEntityNameIndex(const WorldNode& worldNode);

std::filesystem::path findEntityDefinitionFile(
  const GameConfig& gameConfig,
  const EntityDefinitionFileSpec& spec,
  const std::vector<std::filesystem::path>& searchPaths);

inline auto makeInitializeNodeTagsVisitor(TagManager& tagManager)
{
  return kdl::overload(
    [&](auto&& thisLambda, WorldNode& worldNode) {
      worldNode.initializeTags(tagManager);
      worldNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, LayerNode& layerNode) {
      layerNode.initializeTags(tagManager);
      layerNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, GroupNode& groupNode) {
      groupNode.initializeTags(tagManager);
      groupNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, EntityNode& entityNode) {
      entityNode.initializeTags(tagManager);
      entityNode.visitChildren(thisLambda);
    },
    [&](BrushNode& brushNode) { brushNode.initializeTags(tagManager); },
    [&](PatchNode& patchNode) { patchNode.initializeTags(tagManager); });
}

gl::Material* lookupCachedMaterial(
  gl::MaterialManager& manager,
  std::unordered_map<std::string_view, gl::Material*>& cache,
  const std::string& name);

inline auto makeSetMaterialsVisitor(
  gl::MaterialManager& manager,
  std::unordered_map<std::string_view, gl::Material*>& cache)
{
  return kdl::overload(
    [](auto&& thisLambda, WorldNode& worldNode) { worldNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, LayerNode& layerNode) { layerNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, GroupNode& groupNode) { groupNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, EntityNode& entityNode) {
      entityNode.visitChildren(thisLambda);
    },
    [&manager, &cache](BrushNode& brushNode) {
      const auto& brush = brushNode.brush();
      for (size_t i = 0u; i < brush.faceCount(); ++i)
      {
        const auto& face = brush.face(i);
        brushNode.setFaceMaterial(
          i, lookupCachedMaterial(manager, cache, face.materialName()));
      }
      brushNode.clearNeedsMaterialResolve();
    },
    [&manager, &cache](PatchNode& patchNode) {
      patchNode.setMaterial(
        lookupCachedMaterial(manager, cache, patchNode.patch().materialName()));
    });
}

inline auto makeSetEntityDefinitionsVisitor(EntityDefinitionManager& manager)
{
  // this helper lambda must be captured by value
  const auto setEntityDefinition = [&](auto& node) {
    const auto* definition = manager.definition(node);
    node.setDefinition(definition);
  };

  return kdl::overload(
    [=](auto&& thisLambda, WorldNode& worldNode) {
      setEntityDefinition(worldNode);
      worldNode.visitChildren(thisLambda);
    },
    [](auto&& thisLambda, LayerNode& layerNode) { layerNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, GroupNode& groupNode) { groupNode.visitChildren(thisLambda); },
    [=](EntityNode& entityNode) { setEntityDefinition(entityNode); },
    [](BrushNode&) {},
    [](PatchNode&) {});
}

} // namespace map_detail
} // namespace tb::mdl

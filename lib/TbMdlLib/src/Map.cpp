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

#include "mdl/Map.h"

#include "base/Logger.h"
#include "base/SimpleParserStatus.h"
#include "fs/DiskIO.h"
#include "fs/PathInfo.h"
#include "gl/MaterialManager.h"
#include "gl/ResourceManager.h"
#include "mdl/AssetUtils.h"
#include "mdl/Autosaver.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushEntityModelValidator.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushVertexIndex.h"
#include "mdl/BrushNode.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/Command.h"
#include "mdl/CommandProcessor.h"
#include "mdl/Doom3MaterialParser.h"
#include "mdl/DuplicateEntityNameValidator.h"
#include "mdl/EditorContext.h"
#include "mdl/EmptyBrushEntityValidator.h"
#include "mdl/EmptyGroupValidator.h"
#include "mdl/EmptyPropertyKeyValidator.h"
#include "mdl/EmptyPropertyValueValidator.h"
#include "mdl/EntityDefinitionManager.h"
#include "mdl/EntityDefinitionUtils.h"
#include "mdl/EntityLinkManager.h"
#include "mdl/EntityModelManager.h"
#include "mdl/EntityNaming.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityRotationKeyValidator.h"
#include "mdl/EnvironmentConfig.h"
#include "mdl/GameFileSystem.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/IdTech4MaterialName.h"
#include "mdl/InvalidUvScaleValidator.h"
#include "mdl/Issue.h"
#include "mdl/LayerNode.h"
#include "mdl/LinkSourceValidator.h"
#include "mdl/LinkTargetValidator.h"
#include "mdl/LinkedGroupUtils.h"
#include "mdl/LoadEntityDefinitions.h"
#include "mdl/LoadMaterialCollections.h"
#include "mdl/LoadShaders.h"
#include "mdl/LongPropertyKeyValidator.h"
#include "mdl/LongPropertyValueValidator.h"
#include "mdl/Map.h"
#include "mdl/MapFileSerializer.h"
#include "mdl/MapFormat.h"
#include "mdl/MapHeader.h"
#include "mdl/MapTextEncoding.h"
#include "mdl/Map_Assets.h"
#include "mdl/Map_Entities.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/Map_World.h"
#include "mdl/MissingClassnameValidator.h"
#include "mdl/MissingDefinitionValidator.h"
#include "mdl/MissingModValidator.h"
#include "mdl/MixedBrushContentsValidator.h"
#include "mdl/ModelUtils.h"
#include "mdl/NearlyCoplanarFacesValidator.h"
#include "mdl/Node.h"
#include "mdl/NodeHandleManager.h"
#include "mdl/NodeHandles.h"
#include "mdl/NodeIndex.h"
#include "mdl/NodeQueries.h"
#include "mdl/NodeReader.h"
#include "mdl/NodeWriter.h"
#include "mdl/NonIntegerVerticesValidator.h"
#include "mdl/ObjSerializer.h"
#include "mdl/HotspotFitter.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/PatchNode.h"
#include "mdl/PointEntityWithBrushesValidator.h"
#include "mdl/PrefabLibrary.h"
#include "mdl/PropertyKeyWithDoubleQuotationMarksValidator.h"
#include "mdl/PropertyValueWithDoubleQuotationMarksValidator.h"
#include "mdl/PushSelection.h"
#include "mdl/RepeatStack.h"
#include "mdl/SelectionChange.h"
#include "mdl/SoftMapBoundsValidator.h"
#include "mdl/TagManager.h"
#include "mdl/Transaction.h"
#include "mdl/TransactionScope.h"
#include "mdl/UndoableCommand.h"
#include "mdl/UpdateLinkedGroupsCommand.h"
#include "mdl/UpdateLinkedGroupsHelper.h"
#include "mdl/WadPropertyUtils.h"
#include "mdl/WorldBoundsValidator.h"
#include "mdl/WorldNode.h"
#include "mdl/WorldNode.h" // IWYU pragma: keep
#include "mdl/WorldNodePathSeparatorValidator.h"
#include "mdl/WorldReader.h"
#include "version/Version.h"

#include "kd/contracts.h"
#include "kd/path_utils.h"
#include "kd/ranges/to.h"
#include "kd/set_temp.h"
#include "kd/task_manager.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <ranges>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>


namespace tb::mdl
{
namespace
{

auto searchPaths(const WorldNode& worldNode)
{
  return enabledMods(worldNode.entity()) | std::views::transform([](const auto& mod) {
           return std::filesystem::path{mod};
         })
         | kdl::ranges::to<std::vector>();
}

void updateGameFileSystem(
  GameFileSystem& fs,
  const EnvironmentConfig& environmentConfig,
  const GameInfo& gameInfo,
  const std::filesystem::path& gamePath,
  const std::vector<std::filesystem::path>& searchPaths,
  Logger& logger)
{
  fs.initialize(environmentConfig, gameInfo.gameConfig, gamePath, searchPaths, logger);
}

auto createGameFileSystem(
  const EnvironmentConfig& environmentConfig,
  const GameInfo& gameInfo,
  const std::filesystem::path& gamePath,
  const std::vector<std::filesystem::path>& searchPaths,
  Logger& logger)
{
  auto fs = std::make_unique<GameFileSystem>();
  updateGameFileSystem(*fs, environmentConfig, gameInfo, gamePath, searchPaths, logger);
  return fs;
}

template <typename Resource>
auto makeCreateResource(gl::ResourceManager& resourceManager)
{
  return [&](auto resourceLoader) {
    auto resource = std::make_shared<Resource>(std::move(resourceLoader));
    resourceManager.addResource(resource);
    return resource;
  };
}

std::unique_ptr<EntityNameIndex> makeEntityNameIndex(const WorldNode& worldNode)
{
  const auto& naming = worldNode.entityPropertyConfig().naming;
  return naming ? std::make_unique<EntityNameIndex>(naming->nameKey) : nullptr;
}

Result<std::unique_ptr<WorldNode>> loadWorldNode(
  const MapFormat mapFormat,
  const GameConfig& config,
  const vm::bbox3d& worldBounds,
  const std::filesystem::path& path,
  kdl::task_manager& taskManager,
  Logger& logger)
{
  const auto entityPropertyConfig = makeEntityPropertyConfig(config);

  auto parserStatus = SimpleParserStatus{logger};
  return fs::Disk::openFile(path) | kdl::and_then([&](auto file) {
           auto fileReader = file->reader().buffer();
           if (mapFormat == MapFormat::Unknown)
           {
             // Try all formats listed in the game config
             const auto possibleFormats =
               config.fileFormats | std::views::transform([](const auto& formatConfig) {
                 return formatFromName(formatConfig.format);
               })
               | kdl::ranges::to<std::vector>();

             return WorldReader::tryRead(
               fileReader.stringView(),
               possibleFormats,
               worldBounds,
               entityPropertyConfig,
               parserStatus,
               taskManager);
           }

           auto worldReader =
             WorldReader{fileReader.stringView(), mapFormat, entityPropertyConfig};
           return worldReader.read(worldBounds, parserStatus, taskManager);
         });
}

Result<std::unique_ptr<WorldNode>> createWorldNode(
  const MapFormat format,
  const GameConfig& config,
  const vm::bbox3d& worldBounds,
  kdl::task_manager& taskManager,
  Logger& logger)
{
  if (!config.forceEmptyNewMap)
  {
    const auto initialMapFilePath = config.findInitialMap(formatName(format));
    if (
      !initialMapFilePath.empty()
      && fs::Disk::pathInfo(initialMapFilePath) == fs::PathInfo::File)
    {
      return loadWorldNode(
        format, config, worldBounds, initialMapFilePath, taskManager, logger);
    }
  }

  auto worldEntity = Entity{};
  if (!config.forceEmptyNewMap)
  {
    if (
      format == MapFormat::Valve || format == MapFormat::Quake2_Valve
      || format == MapFormat::Quake3_Valve || format == MapFormat::Doom3_Valve)
    {
      worldEntity.addOrUpdateProperty(EntityPropertyKeys::ValveVersion, "220");
    }

    if (config.materialConfig.property)
    {
      worldEntity.addOrUpdateProperty(*config.materialConfig.property, "");
    }
  }

  auto worldNode = std::make_unique<WorldNode>(
    makeEntityPropertyConfig(config), std::move(worldEntity), format);

  if (!config.forceEmptyNewMap)
  {
    const auto builder = BrushBuilder{
      worldNode->mapFormat(),
      worldBounds,
      config.faceAttribsConfig.defaultUvAttributes,
      config.faceAttribsConfig.defaultSurfaceAttributes};
    builder.createCuboid({128.0, 128.0, 32.0}, BrushFace::NoMaterialName)
      | kdl::transform(
        [&](auto b) { worldNode->defaultLayer()->addChild(new BrushNode{std::move(b)}); })
      | kdl::transform_error(
        [&](auto e) { logger.error() << "Could not create default brush: " << e.msg; });
  }

  return worldNode;
}

void setWorldDefaultProperties(
  WorldNode& worldNode,
  EntityDefinitionManager& entityDefinitionManager,
  Notifier<const std::vector<Node*>&>& nodesWillChangeNotifier,
  Notifier<const std::vector<Node*>&>& nodesDidChangeNotifier)
{
  const auto definition =
    entityDefinitionManager.definition(EntityPropertyValues::WorldspawnClassname);

  if (definition && worldNode.entityPropertyConfig().setDefaultProperties)
  {
    const auto nodes = std::vector<Node*>{&worldNode};
    nodesWillChangeNotifier(nodes);

    auto entity = worldNode.entity();
    setDefaultProperties(*definition, entity, SetDefaultPropertyMode::SetAll);
    worldNode.setEntity(std::move(entity));

    nodesDidChangeNotifier(nodes);
  }
}

auto findEntityDefinitionFile(
  const GameConfig& gameConfig,
  const EntityDefinitionFileSpec& spec,
  const std::vector<std::filesystem::path>& searchPaths)
{
  if (spec.type == EntityDefinitionFileSpec::Type::Builtin)
  {
    return gameConfig.findConfigFile(spec.path);
  }

  if (spec.path.is_absolute())
  {
    return spec.path;
  }

  return fs::Disk::resolvePath(searchPaths, spec.path);
}

auto makeInitializeNodeTagsVisitor(TagManager& tagManager)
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

auto makeClearNodeTagsVisitor()
{
  return kdl::overload(
    [](auto&& thisLambda, WorldNode& worldNode) {
      worldNode.clearTags();
      worldNode.visitChildren(thisLambda);
    },
    [](auto&& thisLambda, LayerNode& layerNode) {
      layerNode.clearTags();
      layerNode.visitChildren(thisLambda);
    },
    [](auto&& thisLambda, GroupNode& groupNode) {
      groupNode.clearTags();
      groupNode.visitChildren(thisLambda);
    },
    [](auto&& thisLambda, EntityNode& entityNode) {
      entityNode.clearTags();
      entityNode.visitChildren(thisLambda);
    },
    [](BrushNode& brushNode) { brushNode.clearTags(); },
    [](PatchNode& patchNode) { patchNode.clearTags(); });
}

gl::Material* lookupCachedMaterial(
  gl::MaterialManager& manager,
  std::unordered_map<std::string_view, gl::Material*>& cache,
  const std::string& name)
{
  if (const auto it = cache.find(name); it != cache.end())
  {
    return it->second;
  }
  auto* mat = manager.material(name);
  cache.emplace(name, mat);
  return mat;
}

auto makeSetMaterialsVisitor(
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

auto makeUnsetMaterialsVisitor()
{
  return kdl::overload(
    [](auto&& thisLambda, WorldNode& worldNode) { worldNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, LayerNode& layerNode) { layerNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, GroupNode& groupNode) { groupNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, EntityNode& entityNode) {
      entityNode.visitChildren(thisLambda);
    },
    [](BrushNode& brushNode) {
      const auto& brush = brushNode.brush();
      for (size_t i = 0u; i < brush.faceCount(); ++i)
      {
        brushNode.unsetFaceMaterial(i);
      }
    },
    [](PatchNode& patchNode) { patchNode.setMaterial(nullptr); });
}

auto makeSetEntityDefinitionsVisitor(EntityDefinitionManager& manager)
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

auto makeUnsetEntityDefinitionsVisitor()
{
  return kdl::overload(
    [](auto&& thisLambda, WorldNode& worldNode) {
      worldNode.setDefinition(nullptr);
      worldNode.visitChildren(thisLambda);
    },
    [](auto&& thisLambda, LayerNode& layerNode) { layerNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, GroupNode& groupNode) { groupNode.visitChildren(thisLambda); },
    [](EntityNode& entityNode) { entityNode.setDefinition(nullptr); },
    [](BrushNode&) {},
    [](PatchNode&) {});
}

auto makeSetEntityModelsVisitor(EntityModelManager& manager, Logger& logger)
{
  return kdl::overload(
    [](auto&& thisLambda, WorldNode& world) { world.visitChildren(thisLambda); },
    [](auto&& thisLambda, LayerNode& layer) { layer.visitChildren(thisLambda); },
    [](auto&& thisLambda, GroupNode& group) { group.visitChildren(thisLambda); },
    [&](EntityNode& entityNode) {
      const auto modelSpec =
        safeGetModelSpecification(logger, entityNode.entity().classname(), [&]() {
          return entityNode.entity().modelSpecification();
        });
      const auto* model = manager.model(modelSpec.path);
      entityNode.setModel(model);
    },
    [](BrushNode&) {},
    [](PatchNode&) {});
}

auto makeUnsetEntityModelsVisitor()
{
  return kdl::overload(
    [](auto&& thisLambda, WorldNode& worldNode) { worldNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, LayerNode& layerNode) { layerNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, GroupNode& groupNode) { groupNode.visitChildren(thisLambda); },
    [](EntityNode& entityNode) { entityNode.setModel(nullptr); },
    [](BrushNode&) {},
    [](PatchNode&) {});
}

bool updateLinkedGroups(Map& map)
{
  if (map.isCurrentDocumentStateObservable())
  {
    if (const auto allChangedLinkedGroups = map.worldNode().groupsWithPendingChanges();
        !allChangedLinkedGroups.empty())
    {
      setHasPendingChanges(allChangedLinkedGroups, false);

      auto command = std::make_unique<UpdateLinkedGroupsCommand>(allChangedLinkedGroups);
      return map.executeAndStore(std::move(command));
    }
  }

  return true;
}

class ThrowExceptionCommand : public UndoableCommand
{
public:
  ThrowExceptionCommand()
    : UndoableCommand{"Throw Exception", false}
  {
  }

private:
  bool doPerformDo(Map&) override { throw std::exception{}; }
  bool doPerformUndo(Map&) override { return true; }
};

class BufferedLogger : public Logger
{
public:
  std::vector<std::pair<LogLevel, std::string>> messages;

private:
  void doLog(const LogLevel level, const std::string_view message) override
  {
    messages.emplace_back(level, std::string{message});
  }
};

std::optional<EntityDefinitionFileSpec> entityDefinitionFileForWorld(
  const WorldNode& worldNode, const GameConfig& gameConfig)
{
  if (const auto spec = entityDefinitionFile(worldNode.entity()))
  {
    return spec;
  }
  if (const auto& paths = gameConfig.entityConfig.defFilePaths; !paths.empty())
  {
    return EntityDefinitionFileSpec::makeBuiltin(paths.front());
  }
  return std::nullopt;
}

std::vector<std::filesystem::path> externalSearchPathsFor(
  const EnvironmentConfig& environmentConfig,
  const std::filesystem::path& gamePath,
  const std::filesystem::path& mapPath)
{
  auto result = std::vector<std::filesystem::path>{};
  if (!mapPath.empty() && mapPath.is_absolute())
  {
    result.push_back(mapPath.parent_path());
  }
  if (!gamePath.empty())
  {
    result.push_back(gamePath);
  }
  result.push_back(environmentConfig.appFolderPath);
  return result;
}

MapFormat resolvePlaceholderFormat(const MapFormat mapFormat, const GameConfig& config)
{
  if (mapFormat != MapFormat::Unknown)
  {
    return mapFormat;
  }
  if (!config.fileFormats.empty())
  {
    return formatFromName(config.fileFormats.front().format);
  }
  return MapFormat::Standard;
}

Result<std::unique_ptr<WorldNode>> loadWorldNodeWithProgress(
  const MapFormat mapFormat,
  const GameConfig& config,
  const vm::bbox3d& worldBounds,
  const std::filesystem::path& path,
  kdl::task_manager& taskManager,
  Logger& logger,
  const MapReadProgress& progress)
{
  const auto entityPropertyConfig = makeEntityPropertyConfig(config);

  auto parserStatus = SimpleParserStatus{logger};
  return fs::Disk::openFile(path) | kdl::and_then([&](auto file) {
           auto fileReader = file->reader().buffer();
           if (mapFormat == MapFormat::Unknown)
           {
             const auto possibleFormats =
               config.fileFormats | std::views::transform([](const auto& formatConfig) {
                 return formatFromName(formatConfig.format);
               })
               | kdl::ranges::to<std::vector>();

             return WorldReader::tryRead(
               fileReader.stringView(),
               possibleFormats,
               worldBounds,
               entityPropertyConfig,
               parserStatus,
               taskManager,
               WorldReaderNodeTree::Build,
               progress);
           }

           auto worldReader =
             WorldReader{fileReader.stringView(), mapFormat, entityPropertyConfig};
           return worldReader.read(
             worldBounds, parserStatus, taskManager, WorldReaderNodeTree::Build, progress);
         });
}

} // namespace

PreparedMapLoad::PreparedMapLoad() = default;
PreparedMapLoad::~PreparedMapLoad() = default;
PreparedMapLoad::PreparedMapLoad(PreparedMapLoad&&) noexcept = default;
PreparedMapLoad& PreparedMapLoad::operator=(PreparedMapLoad&&) noexcept = default;

const std::string Map::DefaultDocumentName("unnamed.map");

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

  void workerLoop()
  {
    workerThreadId.store(std::this_thread::get_id(), std::memory_order_relaxed);
    while (true)
    {
      PendingJob job;
      SaveWriterFn writer;
      {
        auto lock = std::unique_lock{mutex};
        cv.wait(lock, [this]() { return stopping || !pendingQueue.empty(); });
        if (stopping && pendingQueue.empty())
        {
          workerThreadId.store(std::thread::id{}, std::memory_order_relaxed);
          return;
        }
        job = std::move(pendingQueue.front());
        pendingQueue.pop_front();
        inFlight = true;
        writer = testWriter;
      }

      auto debugLogs = std::vector<std::string>{};
      auto infoLog = std::string{};
      auto errorLog = std::string{};
      auto targetPath = job.path;
      Result<void> writeResult = kdl::void_success;

      try
      {
        if (job.kind == Kind::Autosave)
        {
          writeResult =
            prepareAutosaveBackupPath(job.path, job.maxBackups, &debugLogs)
            | kdl::and_then([&](const auto& backupFilePath) {
                targetPath = backupFilePath;
                return (writer ? writer(backupFilePath, job.snapshot)
                               : job.snapshot.writeToFile(backupFilePath))
                       | kdl::transform([&]() {
                           infoLog = fmt::format(
                             "Created autosave backup at {}", backupFilePath.string());
                         });
              });
          if (!writeResult)
          {
            errorLog = fmt::format(
              "Aborting autosave: {}", std::get<Error>(writeResult.error()).msg);
          }
        }
        else
        {
          writeResult =
            writer ? writer(targetPath, job.snapshot) : job.snapshot.writeToFile(targetPath);
          if (!writeResult)
          {
            errorLog = fmt::format(
              "Could not save document: {}", std::get<Error>(writeResult.error()).msg);
          }
        }
      }
      catch (const std::exception& e)
      {
        writeResult = Error{e.what()};
        errorLog = fmt::format("Could not save document: {}", e.what());
      }
      catch (...)
      {
        writeResult = Error{"Unknown exception while saving document"};
        errorLog = "Could not save document: Unknown exception";
      }

      const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - job.startTime);

      std::function<void()> callbackCopy;
      {
        auto lock = std::unique_lock{mutex};
        completedQueue.push_back(CompletedJob{
          job.kind,
          std::move(targetPath),
          job.savedModificationCount,
          elapsedMs,
          std::move(writeResult),
          std::move(debugLogs),
          std::move(infoLog),
          std::move(errorLog)});
        inFlight = false;
        if (pendingQueue.empty())
        {
          idleCv.notify_all();
        }
        callbackCopy = onCompletedCallback;
      }

      if (callbackCopy)
      {
        callbackCopy();
      }
    }
  }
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

Map::Map(
  const EnvironmentConfig& environmentConfig,
  const GameInfo& gameInfo,
  std::filesystem::path gamePath,
  std::unique_ptr<WorldNode> worldNode,
  const vm::bbox3d& worldBounds,
  kdl::task_manager& taskManager,
  gl::ResourceManager& resourceManager,
  Logger& logger)
  : Map{
      environmentConfig,
      gameInfo,
      std::move(gamePath),
      std::move(worldNode),
      worldBounds,
      DefaultDocumentName,
      taskManager,
      resourceManager,
      logger}
{
  setWorldDefaultProperties(
    *m_worldNode,
    *m_entityDefinitionManager,
    nodesWillChangeNotifier,
    nodesDidChangeNotifier);
}

Map::Map(
  const EnvironmentConfig& environmentConfig,
  const GameInfo& gameInfo,
  std::filesystem::path gamePath,
  std::unique_ptr<WorldNode> worldNode,
  const vm::bbox3d& worldBounds,
  std::filesystem::path path,
  kdl::task_manager& taskManager,
  gl::ResourceManager& resourceManager,
  Logger& logger)
  : m_environmentConfig{environmentConfig}
  , m_gameInfo{gameInfo}
  , m_gamePath{gamePath}
  , m_gameFileSystem{createGameFileSystem(
      m_environmentConfig, m_gameInfo, m_gamePath, searchPaths(*worldNode), logger)}
  , m_taskManager{taskManager}
  , m_resourceManager{resourceManager}
  , m_logger{logger}
  , m_entityDefinitionManager{std::make_unique<EntityDefinitionManager>()}
  , m_entityModelManager{std::make_unique<EntityModelManager>(
      m_gameInfo,
      *m_gameFileSystem,
      makeCreateResource<EntityModelDataResource>(m_resourceManager),
      logger)}
  , m_materialManager{std::make_unique<gl::MaterialManager>(logger)}
  , m_tagManager{std::make_unique<TagManager>()}
  , m_editorContext{std::make_unique<EditorContext>()}
  , m_grid{std::make_unique<Grid>(4)}
  , m_worldNode{std::move(worldNode)}
  , m_worldBounds{worldBounds}
  , m_nodeIndex{std::make_unique<NodeIndex>()}
  , m_brushVertexIndex{std::make_unique<BrushVertexIndex>()}
  , m_entityLinkManager{std::make_unique<EntityLinkManager>(*m_nodeIndex)}
  , m_entityNameIndex{makeEntityNameIndex(*m_worldNode)}
  , m_currentMaterialName{BrushFace::NoMaterialName}
  , m_repeatStack{std::make_unique<RepeatStack>()}
  , m_commandProcessor{std::make_unique<CommandProcessor>(*this)}
  , m_path{std::move(path)}
  , m_selection{*this}
  , m_prefabLibrary{std::make_unique<PrefabLibrary>(*this)}
  , m_hotspotLibrary{std::make_unique<HotspotLibrary>(*this)}
  , m_hotspotMapSeed{std::hash<std::string>{}(m_path.generic_string())}
  , m_asyncSave{std::make_unique<AsyncSaveState>()}
{
  m_nodeHandles.registerHandleType<VertexHandle>();
  m_nodeHandles.registerHandleType<ControlPointHandle>();
  m_nodeHandles.registerHandleType<EdgeHandle>();
  m_nodeHandles.registerHandleType<FaceHandle>();

  connectObservers();
  m_prefabLibrary->connectObserversAfterMap();

  editorContext().setCurrentLayer(m_worldNode->defaultLayer());

  reloadShaders();

  loadAssets();
  registerValidators();
  registerSmartTags();

  initializeAllNodeTags();
  initializeNodeIndex();
  initializeEntityLinks();
}

Map::Map(
  PlaceholderTag,
  const EnvironmentConfig& environmentConfig,
  const GameInfo& gameInfo,
  std::filesystem::path gamePath,
  std::unique_ptr<WorldNode> worldNode,
  const vm::bbox3d& worldBounds,
  kdl::task_manager& taskManager,
  gl::ResourceManager& resourceManager,
  Logger& logger)
  : m_environmentConfig{environmentConfig}
  , m_gameInfo{gameInfo}
  , m_gamePath{std::move(gamePath)}
  , m_gameFileSystem{std::make_unique<GameFileSystem>()}
  , m_taskManager{taskManager}
  , m_resourceManager{resourceManager}
  , m_logger{logger}
  , m_entityDefinitionManager{std::make_unique<EntityDefinitionManager>()}
  , m_entityModelManager{std::make_unique<EntityModelManager>(
      m_gameInfo,
      *m_gameFileSystem,
      makeCreateResource<EntityModelDataResource>(m_resourceManager),
      logger)}
  , m_materialManager{std::make_unique<gl::MaterialManager>(logger)}
  , m_tagManager{std::make_unique<TagManager>()}
  , m_editorContext{std::make_unique<EditorContext>()}
  , m_grid{std::make_unique<Grid>(4)}
  , m_worldNode{std::move(worldNode)}
  , m_worldBounds{worldBounds}
  , m_nodeIndex{std::make_unique<NodeIndex>()}
  , m_brushVertexIndex{std::make_unique<BrushVertexIndex>()}
  , m_entityLinkManager{std::make_unique<EntityLinkManager>(*m_nodeIndex)}
  , m_entityNameIndex{makeEntityNameIndex(*m_worldNode)}
  , m_currentMaterialName{BrushFace::NoMaterialName}
  , m_repeatStack{std::make_unique<RepeatStack>()}
  , m_commandProcessor{std::make_unique<CommandProcessor>(*this)}
  , m_path{DefaultDocumentName}
  , m_selection{*this}
  , m_prefabLibrary{std::make_unique<PrefabLibrary>(*this)}
  , m_hotspotLibrary{std::make_unique<HotspotLibrary>(*this)}
  , m_hotspotMapSeed{std::hash<std::string>{}(m_path.generic_string())}
  , m_asyncSave{std::make_unique<AsyncSaveState>()}
{
  m_nodeHandles.registerHandleType<VertexHandle>();
  m_nodeHandles.registerHandleType<ControlPointHandle>();
  m_nodeHandles.registerHandleType<EdgeHandle>();
  m_nodeHandles.registerHandleType<FaceHandle>();

  connectObservers();
  m_prefabLibrary->connectObserversAfterMap();

  editorContext().setCurrentLayer(m_worldNode->defaultLayer());
  registerValidators();
}

Map::Map(
  PreparedTag,
  PreparedMapLoad prepared,
  kdl::task_manager& taskManager,
  gl::ResourceManager& resourceManager,
  Logger& logger)
  : m_environmentConfig{*prepared.environmentConfig}
  , m_gameInfo{*prepared.gameInfo}
  , m_gamePath{std::move(prepared.gamePath)}
  , m_gameFileSystem{std::move(prepared.gameFileSystem)}
  , m_taskManager{taskManager}
  , m_resourceManager{resourceManager}
  , m_logger{logger}
  , m_entityDefinitionManager{std::move(prepared.entityDefinitionManager)}
  , m_entityModelManager{std::make_unique<EntityModelManager>(
      m_gameInfo,
      *m_gameFileSystem,
      makeCreateResource<EntityModelDataResource>(m_resourceManager),
      logger)}
  , m_materialManager{std::move(prepared.materialManager)}
  , m_tagManager{std::move(prepared.tagManager)}
  , m_editorContext{std::make_unique<EditorContext>()}
  , m_grid{std::make_unique<Grid>(4)}
  , m_worldNode{std::move(prepared.worldNode)}
  , m_worldBounds{prepared.worldBounds}
  , m_nodeIndex{std::move(prepared.nodeIndex)}
  , m_brushVertexIndex{std::make_unique<BrushVertexIndex>()}
  , m_entityLinkManager{std::move(prepared.entityLinkManager)}
  , m_entityNameIndex{std::move(prepared.entityNameIndex)}
  , m_currentMaterialName{BrushFace::NoMaterialName}
  , m_repeatStack{std::make_unique<RepeatStack>()}
  , m_commandProcessor{std::make_unique<CommandProcessor>(*this)}
  , m_path{std::move(prepared.path)}
  , m_selection{*this}
  , m_prefabLibrary{std::make_unique<PrefabLibrary>(*this)}
  , m_hotspotLibrary{std::make_unique<HotspotLibrary>(*this)}
  , m_hotspotMapSeed{std::hash<std::string>{}(m_path.generic_string())}
  , m_asyncSave{std::make_unique<AsyncSaveState>()}
{
  m_nodeHandles.registerHandleType<VertexHandle>();
  m_nodeHandles.registerHandleType<ControlPointHandle>();
  m_nodeHandles.registerHandleType<EdgeHandle>();
  m_nodeHandles.registerHandleType<FaceHandle>();

  connectObservers();
  m_prefabLibrary->connectObserversAfterMap();

  editorContext().setCurrentLayer(m_worldNode->defaultLayer());

  m_entityModelManager->setShaders(std::move(prepared.shaders));
  setEntityModels();
  registerValidators();
}

Map::ScopedPreserveNodeIndex::ScopedPreserveNodeIndex(Map& map, const bool active)
  : m_map{map}
  , m_active{active}
{
  if (m_active)
  {
    ++m_map.m_preserveNodeIndexDepth;
  }
}

Map::ScopedPreserveNodeIndex::~ScopedPreserveNodeIndex()
{
  if (m_active && m_map.m_preserveNodeIndexDepth > 0u)
  {
    --m_map.m_preserveNodeIndexDepth;
  }
}

BrushVertexIndex& Map::brushVertexIndex()
{
  m_brushVertexIndex->ensureBuilt(*m_worldNode);
  return *m_brushVertexIndex;
}

const BrushVertexIndex& Map::brushVertexIndex() const
{
  m_brushVertexIndex->ensureBuilt(*m_worldNode);
  return *m_brushVertexIndex;
}

bool Map::lastNodesChangeAffectedVisibilityFilters() const
{
  return m_lastNodesChangeAffectedVisibilityFilters;
}

Map::~Map()
{
  if (m_asyncSave)
  {
    setOnSaveCompletedCallback({});
    waitForPendingSavesOnly();
    m_asyncSave->stop();
  }
}

Result<std::unique_ptr<Map>> Map::createMap(
  const EnvironmentConfig& environmentConfig,
  const GameInfo& gameInfo,
  std::filesystem::path gamePath,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  kdl::task_manager& taskManager,
  gl::ResourceManager& resourceManager,
  Logger& logger)
{
  logger.info() << "Creating new document";

  return createWorldNode(mapFormat, gameInfo.gameConfig, worldBounds, taskManager, logger)
         | kdl::transform([&](auto worldNode) {
             return std::make_unique<Map>(
               environmentConfig,
               gameInfo,
               std::move(gamePath),
               std::move(worldNode),
               worldBounds,
               taskManager,
               resourceManager,
               logger);
           });
}

Result<std::unique_ptr<Map>> Map::loadMap(
  const EnvironmentConfig& environmentConfig,
  const GameInfo& gameInfo,
  std::filesystem::path gamePath,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  std::filesystem::path path,
  kdl::task_manager& taskManager,
  gl::ResourceManager& resourceManager,
  Logger& logger)
{
  if (!path.is_absolute())
  {
    return Error{"Path must be absolute"};
  }

  logger.info() << "Loading document from " << path;

  return loadWorldNode(
           mapFormat, gameInfo.gameConfig, worldBounds, path, taskManager, logger)
         | kdl::transform([&](auto worldNode) {
             return std::make_unique<Map>(
               environmentConfig,
               gameInfo,
               std::move(gamePath),
               std::move(worldNode),
               worldBounds,
               std::move(path),
               taskManager,
               resourceManager,
               logger);
           });
}

std::unique_ptr<Map> Map::createPlaceholder(
  const EnvironmentConfig& environmentConfig,
  const GameInfo& gameInfo,
  std::filesystem::path gamePath,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  kdl::task_manager& taskManager,
  gl::ResourceManager& resourceManager,
  Logger& logger)
{
  const auto resolvedFormat = resolvePlaceholderFormat(mapFormat, gameInfo.gameConfig);
  auto worldNode = std::make_unique<WorldNode>(
    makeEntityPropertyConfig(gameInfo.gameConfig), Entity{}, resolvedFormat);

  return std::unique_ptr<Map>{new Map{
    PlaceholderTag{},
    environmentConfig,
    gameInfo,
    std::move(gamePath),
    std::move(worldNode),
    worldBounds,
    taskManager,
    resourceManager,
    logger}};
}

Result<PreparedMapLoad> Map::prepareLoadMap(
  const EnvironmentConfig& environmentConfig,
  const GameInfo& gameInfo,
  std::filesystem::path gamePath,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  std::filesystem::path path,
  kdl::task_manager& taskManager,
  const MapReadProgress& progress)
{
  if (!path.is_absolute())
  {
    return Error{"Path must be absolute"};
  }

  const auto isCancelled = [&]() {
    return progress.cancelFlag && progress.cancelFlag->load(std::memory_order_relaxed);
  };
  const auto reportProgress = [&](const int pct) {
    if (progress.onProgress)
    {
      progress.onProgress(std::clamp(pct, 0, 100));
    }
  };

  if (isCancelled())
  {
    return Error{"Cancelled"};
  }

  auto workerLogger = BufferedLogger{};
  workerLogger.info() << "Loading document from " << path;

  reportProgress(2);

  const auto readerProgress = MapReadProgress{
    progress.cancelFlag,
    progress.onProgress ? std::function<void(int)>{[&](const int readerPct) {
      reportProgress(5 + (readerPct * 60) / 100);
    }}
                        : std::function<void(int)>{}};

  auto worldNodeResult = loadWorldNodeWithProgress(
    mapFormat,
    gameInfo.gameConfig,
    worldBounds,
    path,
    taskManager,
    workerLogger,
    readerProgress);
  if (!worldNodeResult)
  {
    return std::get<Error>(worldNodeResult.error());
  }
  if (isCancelled())
  {
    return Error{"Cancelled"};
  }

  auto prepared = PreparedMapLoad{};
  prepared.environmentConfig = &environmentConfig;
  prepared.gameInfo = &gameInfo;
  prepared.gamePath = std::move(gamePath);
  prepared.worldBounds = worldBounds;
  prepared.path = std::move(path);
  prepared.worldNode = std::move(worldNodeResult).value();

  reportProgress(68);
  prepared.gameFileSystem = createGameFileSystem(
    environmentConfig,
    gameInfo,
    prepared.gamePath,
    searchPaths(*prepared.worldNode),
    workerLogger);
  if (isCancelled())
  {
    return Error{"Cancelled"};
  }

  reportProgress(72);
  auto loadedShaders =
    loadShaderFiles(
      *prepared.gameFileSystem,
      gameInfo.gameConfig.materialConfig,
      taskManager,
      workerLogger)
    | kdl::transform([&](auto loaded) {
        workerLogger.info() << "Found " << loaded.shaders.size() << " shaders";
        return loaded;
      })
    | kdl::if_error([&](const auto& e) {
        workerLogger.error() << "Failed to reload shaders: " << e.msg;
      })
    | kdl::value_or(LoadedShaders{});
  prepared.shaders = std::make_shared<const IndexedShaders>(std::move(loadedShaders));
  if (isCancelled())
  {
    return Error{"Cancelled"};
  }

  reportProgress(78);
  prepared.entityDefinitionManager = std::make_unique<EntityDefinitionManager>();
  if (const auto spec =
        entityDefinitionFileForWorld(*prepared.worldNode, gameInfo.gameConfig))
  {
    const auto extSearchPaths =
      externalSearchPathsFor(environmentConfig, prepared.gamePath, prepared.path);
    const auto defPath =
      findEntityDefinitionFile(gameInfo.gameConfig, *spec, extSearchPaths);
    const auto& defaultColor = gameInfo.gameConfig.entityConfig.defaultColor;
    auto defStatus = SimpleParserStatus{workerLogger};

    mdl::loadEntityDefinitions(defPath, defaultColor, defStatus)
      | kdl::transform([&](auto entityDefinitions) {
          workerLogger.info() << fmt::format(
            "Loaded entity definition file {}", defPath.filename());

          addOrSetDefaultEntityLinkProperties(entityDefinitions);
          addOrConvertOriginProperties(entityDefinitions);

          prepared.entityDefinitionManager->setDefinitions(std::move(entityDefinitions));
        })
      | kdl::transform_error([&](auto e) {
          switch (spec->type)
          {
          case EntityDefinitionFileSpec::Type::Builtin:
            workerLogger.error() << "Could not load builtin entity definition file '"
                                 << spec->path << "': " << e.msg;
            break;
          case EntityDefinitionFileSpec::Type::External:
            workerLogger.error() << "Could not load external entity definition file '"
                                 << spec->path << "': " << e.msg;
            break;
          }
        });
  }
  prepared.worldNode->accept(
    makeSetEntityDefinitionsVisitor(*prepared.entityDefinitionManager));
  if (isCancelled())
  {
    return Error{"Cancelled"};
  }

  reportProgress(82);
  if (const auto* wadStr = prepared.worldNode->entity().property(EntityPropertyKeys::Wad))
  {
    const auto wadSearchPaths = std::vector<std::filesystem::path>{
      prepared.path.parent_path(),
      prepared.gamePath,
      environmentConfig.appFolderPath,
    };
    const auto wadPaths = splitWadProperty(*wadStr)
                          | std::views::transform([](const auto& pathStr) {
                              return std::filesystem::path{pathStr};
                            })
                          | kdl::ranges::to<std::vector>();
    prepared.gameFileSystem->reloadWads(
      gameInfo.gameConfig.materialConfig.root, wadSearchPaths, wadPaths, workerLogger);
  }
  prepared.gameFileSystem->reload() | kdl::transform_error([&](auto e) {
    workerLogger.error() << "Could not reload game file systems: " + e.msg;
  });

  prepared.materialManager = std::make_unique<gl::MaterialManager>(workerLogger);
  const auto stagingCreateResource = gl::CreateTextureResource{[&](auto resourceLoader) {
    auto resource = std::make_shared<gl::TextureResource>(std::move(resourceLoader));
    prepared.pendingTextureResources.push_back(resource);
    return resource;
  }};
  loadMaterialCollections(
    *prepared.gameFileSystem,
    gameInfo.gameConfig.materialConfig,
    *prepared.shaders,
    stagingCreateResource,
    workerLogger)
    | kdl::transform([&](auto materialCollections) {
        prepared.materialManager->setMaterialCollections(std::move(materialCollections));
      })
    | kdl::transform_error([&](auto e) {
        workerLogger.error() << "Could not reload material collections: " + e.msg;
      });
  if (isCancelled())
  {
    return Error{"Cancelled"};
  }

  auto materialCache = std::unordered_map<std::string_view, gl::Material*>{};
  prepared.worldNode->accept(
    makeSetMaterialsVisitor(*prepared.materialManager, materialCache));
  if (isCancelled())
  {
    return Error{"Cancelled"};
  }

  reportProgress(90);
  prepared.tagManager = std::make_unique<TagManager>();
  prepared.tagManager->registerSmartTags(gameInfo.gameConfig.smartTags);
  prepared.worldNode->accept(makeInitializeNodeTagsVisitor(*prepared.tagManager));
  if (isCancelled())
  {
    return Error{"Cancelled"};
  }

  reportProgress(95);
  prepared.nodeIndex = std::make_unique<NodeIndex>();
  prepared.nodeIndex->addNodes({prepared.worldNode.get()}, true);

  prepared.entityNameIndex = makeEntityNameIndex(*prepared.worldNode);
  if (prepared.entityNameIndex)
  {
    prepared.worldNode->accept(kdl::overload(
      [&](auto&& self, WorldNode& world) {
        prepared.entityNameIndex->addEntityNode(world);
        world.visitChildren(self);
      },
      [](auto&& self, LayerNode& layer) { layer.visitChildren(self); },
      [](auto&& self, GroupNode& group) { group.visitChildren(self); },
      [&](EntityNode& entityNode) {
        prepared.entityNameIndex->addEntityNode(entityNode);
      },
      [](BrushNode&) {},
      [](PatchNode&) {}));
  }

  prepared.entityLinkManager = std::make_unique<EntityLinkManager>(*prepared.nodeIndex);
  prepared.worldNode->accept(kdl::overload(
    [&](auto&& self, WorldNode& world) {
      prepared.entityLinkManager->addEntityNode(world);
      world.visitChildren(self);
    },
    [](auto&& self, LayerNode& layer) { layer.visitChildren(self); },
    [](auto&& self, GroupNode& group) { group.visitChildren(self); },
    [&](EntityNode& entityNode) {
      prepared.entityLinkManager->addEntityNode(entityNode);
    },
    [](BrushNode&) {},
    [](PatchNode&) {}));

  prepared.logMessages = std::move(workerLogger.messages);
  reportProgress(100);
  return prepared;
}

Result<PreparedMapLoad> Map::prepareLoadMap(
  const EnvironmentConfig& environmentConfig,
  const GameInfo& gameInfo,
  std::filesystem::path gamePath,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  std::filesystem::path path,
  kdl::task_manager& taskManager)
{
  return prepareLoadMap(
    environmentConfig,
    gameInfo,
    std::move(gamePath),
    mapFormat,
    worldBounds,
    std::move(path),
    taskManager,
    MapReadProgress{});
}

std::unique_ptr<Map> Map::finishLoadMap(
  PreparedMapLoad prepared,
  kdl::task_manager& taskManager,
  gl::ResourceManager& resourceManager,
  Logger& logger)
{
  for (const auto& [level, msg] : prepared.logMessages)
  {
    logger.log(level, msg);
  }
  prepared.logMessages.clear();

  for (auto& resource : prepared.pendingTextureResources)
  {
    resourceManager.addResource(std::move(resource));
  }
  prepared.pendingTextureResources.clear();

  prepared.materialManager->setLogger(logger);

  return std::unique_ptr<Map>{
    new Map{PreparedTag{}, std::move(prepared), taskManager, resourceManager, logger}};
}

Logger& Map::logger()
{
  return m_logger;
}

kdl::task_manager& Map::taskManager()
{
  return m_taskManager;
}

gl::ResourceManager& Map::resourceManager()
{
  return m_resourceManager;
}

const gl::ResourceManager& Map::resourceManager() const
{
  return m_resourceManager;
}

EntityDefinitionManager& Map::entityDefinitionManager()
{
  return *m_entityDefinitionManager;
}

const EntityDefinitionManager& Map::entityDefinitionManager() const
{
  return *m_entityDefinitionManager;
}

EntityModelManager& Map::entityModelManager()
{
  return *m_entityModelManager;
}

const EntityModelManager& Map::entityModelManager() const
{
  return *m_entityModelManager;
}

PrefabLibrary& Map::prefabLibrary()
{
  return *m_prefabLibrary;
}

const PrefabLibrary& Map::prefabLibrary() const
{
  return *m_prefabLibrary;
}

HotspotLibrary& Map::hotspotLibrary()
{
  return *m_hotspotLibrary;
}

const HotspotLibrary& Map::hotspotLibrary() const
{
  return *m_hotspotLibrary;
}

HotspotSessionState& Map::hotspotSessionState()
{
  return m_hotspotSessionState;
}

const HotspotSessionState& Map::hotspotSessionState() const
{
  return m_hotspotSessionState;
}

uint64_t Map::hotspotMapSeed() const
{
  return m_hotspotMapSeed;
}

bool Map::isHotspotIslandEnabled(
  const std::string& sheetKey, const uint32_t islandId) const
{
  return m_hotspotSessionState.isIslandEnabled(sheetKey, islandId);
}

void Map::setHotspotIslandEnabled(
  const std::string& sheetKey, const uint32_t islandId, const bool enabled)
{
  if (m_hotspotSessionState.isIslandEnabled(sheetKey, islandId) != enabled)
  {
    m_hotspotSessionState.setIslandEnabled(sheetKey, islandId, enabled);
    hotspotSessionDidChangeNotifier();
  }
}

bool Map::toggleHotspotIslandEnabled(
  const std::string& sheetKey, const uint32_t islandId)
{
  const bool next = m_hotspotSessionState.toggleIslandEnabled(sheetKey, islandId);
  hotspotSessionDidChangeNotifier();
  return next;
}

bool Map::isHotspotIslandRandomRotation(
  const std::string& sheetKey, const uint32_t islandId) const
{
  return m_hotspotSessionState.isIslandRandomRotation(sheetKey, islandId);
}

void Map::setHotspotIslandRandomRotation(
  const std::string& sheetKey, const uint32_t islandId, const bool enabled)
{
  if (m_hotspotSessionState.isIslandRandomRotation(sheetKey, islandId) != enabled)
  {
    m_hotspotSessionState.setIslandRandomRotation(sheetKey, islandId, enabled);
    hotspotSessionDidChangeNotifier();
  }
}

bool Map::toggleHotspotIslandRandomRotation(
  const std::string& sheetKey, const uint32_t islandId)
{
  const bool next = m_hotspotSessionState.toggleIslandRandomRotation(sheetKey, islandId);
  hotspotSessionDidChangeNotifier();
  return next;
}

void Map::resetHotspotSheetRegions(const std::string& sheetKey)
{
  if (m_hotspotSessionState.disabledIslandCount(sheetKey) > 0u)
  {
    m_hotspotSessionState.resetSheetRegions(sheetKey);
    hotspotSessionDidChangeNotifier();
  }
}

const std::string& Map::selectedHotspotSheetKey() const
{
  return m_hotspotSessionState.selectedSheetKey();
}

void Map::setSelectedHotspotSheetKey(std::string sheetKey)
{
  m_armedPaintSource =
    sheetKey.empty() ? ArmedPaintSource::Material : ArmedPaintSource::HotspotSheet;

  if (m_hotspotSessionState.selectedSheetKey() != sheetKey)
  {
    m_hotspotSessionState.setSelectedSheetKey(std::move(sheetKey));
    hotspotSessionDidChangeNotifier();
  }
}

gl::MaterialManager& Map::materialManager()
{
  return *m_materialManager;
}

const gl::MaterialManager& Map::materialManager() const
{
  return *m_materialManager;
}

TagManager& Map::tagManager()
{
  return *m_tagManager;
}

const TagManager& Map::tagManager() const
{
  return *m_tagManager;
}

EditorContext& Map::editorContext()
{
  return *m_editorContext;
}

const EditorContext& Map::editorContext() const
{
  return *m_editorContext;
}

Grid& Map::grid()
{
  return *m_grid;
}

const Grid& Map::grid() const
{
  return *m_grid;
}

const EnvironmentConfig& Map::environmentConfig() const
{
  return m_environmentConfig;
}

const GameInfo& Map::gameInfo() const
{
  return m_gameInfo;
}

const vm::bbox3d& Map::worldBounds() const
{
  return m_worldBounds;
}

const WorldNode& Map::worldNode() const
{
  return *m_worldNode;
}

WorldNode& Map::worldNode()
{
  return *m_worldNode;
}

MapTextEncoding Map::encoding() const
{
  return MapTextEncoding::Quake;
}

NodeHandleManager& Map::nodeHandles()
{
  return m_nodeHandles;
}

const NodeHandleManager& Map::nodeHandles() const
{
  return m_nodeHandles;
}

const std::string& Map::currentMaterialName() const
{
  return m_currentMaterialName;
}

void Map::setCurrentMaterialName(const std::string& currentMaterialName)
{
  if (m_currentMaterialName != currentMaterialName)
  {
    m_currentMaterialName = currentMaterialName;
    currentMaterialNameDidChangeNotifier();
  }
}

ArmedPaintSource Map::armedPaintSource() const
{
  return m_armedPaintSource;
}

void Map::setArmedPaintSource(const ArmedPaintSource armedPaintSource)
{
  m_armedPaintSource = armedPaintSource;
}

CommandProcessor& Map::commandProcessor()
{
  return *m_commandProcessor;
}

const CommandProcessor& Map::commandProcessor() const
{
  return *m_commandProcessor;
}

const EntityLinkManager& Map::entityLinkManager() const
{
  return *m_entityLinkManager;
}

const EntityNameIndex* Map::entityNameIndex() const
{
  return m_entityNameIndex.get();
}

const std::filesystem::path& Map::gamePath() const
{
  return m_gamePath;
}

const GameFileSystem& Map::gameFileSystem() const
{
  return *m_gameFileSystem;
}

void Map::setGamePath(std::filesystem::path gamePath)
{
  if (gamePath != m_gamePath)
  {
    // The reload below frees every material: tell the listeners first (tool previews
    // hold material pointers) and again when the new ones are in place.
    const auto notifyMaterialCollections = NotifyBeforeAndAfter{
      materialCollectionsWillChangeNotifier, materialCollectionsDidChangeNotifier};

    m_gamePath = std::move(gamePath);

    updateGameFileSystem();

    clearEntityModels();
    setEntityModels();

    reloadMaterials();
    setMaterials();
  }
}

Result<std::unique_ptr<Map>> Map::reload()
{
  if (!persistent())
  {
    return Error{"Cannot reload transient document"};
  }

  (void)waitForPendingSaves();

  return loadMap(
    environmentConfig(),
    gameInfo(),
    gamePath(),
    m_worldNode->mapFormat(),
    m_worldBounds,
    m_path,
    taskManager(),
    m_resourceManager,
    logger());
}

SerializedMapSnapshot Map::gatherSerializedMap() const
{
  const auto generator =
    fmt::format("TrenchBroom {} (Build {})", VERSION_STR, BUILD_ID_STR);

  auto headerStream = std::ostringstream{};
  writeMapHeader(
    headerStream, gameInfo().gameConfig.name, m_worldNode->mapFormat(), generator);

  auto snapshot = SerializedMapSnapshot{};
  snapshot.appendTransient(headerStream.str());

  auto writer = NodeWriter{*m_worldNode, snapshot};
  writer.setExporting(false);
  writer.writeMap(m_taskManager);
  return snapshot;
}

Result<void> Map::save()
{
  return saveAs(m_path);
}

Result<void> Map::saveAs(const std::filesystem::path& path)
{
  (void)waitForPendingSaves();

  return saveTo(path).transform([&]() {
    setLastSaveModificationCount();
    setPath(path);
    mapWasSavedNotifier();
  });
}

Result<void> Map::saveTo(const std::filesystem::path& path) const
{
  if (!path.is_absolute())
  {
    return Error{"Path must be absolute"};
  }

  waitForPendingSavesOnly();

  m_logger.info() << "Saving document to " << path;

  auto snapshot = gatherSerializedMap();
  SaveWriterFn writer;
  if (m_asyncSave)
  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    writer = m_asyncSave->testWriter;
  }

  // R1-pf3-6: a failed write is an error, so that saveAs keeps the old path and
  // modification count and its callers report it
  return (writer ? writer(path, snapshot) : snapshot.writeToFile(path))
         | kdl::or_else([&](auto e) {
             m_logger.error() << "Could not save document: " << e.msg;
             return Result<void>{std::move(e)};
           });
}

Result<void> Map::saveAsync()
{
  return saveAsAsync(m_path);
}

Result<void> Map::saveAsAsync(const std::filesystem::path& path)
{
  if (!path.is_absolute())
  {
    return Error{"Path must be absolute"};
  }

  (void)waitForPendingSaves();

  m_logger.info() << "Saving document to " << path;

  auto job = AsyncSaveState::PendingJob{
    AsyncSaveState::Kind::PrimarySave,
    path,
    50u,
    m_modificationCount,
    std::chrono::steady_clock::now(),
    gatherSerializedMap()};

  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    m_asyncSave->ensureStartedLocked();
    m_asyncSave->pendingQueue.push_back(std::move(job));
  }
  m_asyncSave->cv.notify_one();
  return kdl::void_success;
}

Result<void> Map::saveToAsync(const std::filesystem::path& path, const bool isAutosave)
{
  if (!path.is_absolute())
  {
    return Error{"Path must be absolute"};
  }

  (void)waitForPendingSaves();

  if (!isAutosave)
  {
    m_logger.info() << "Saving document to " << path;
  }

  auto job = AsyncSaveState::PendingJob{
    AsyncSaveState::Kind::SaveTo,
    path,
    50u,
    m_modificationCount,
    std::chrono::steady_clock::now(),
    gatherSerializedMap()};

  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    m_asyncSave->ensureStartedLocked();
    m_asyncSave->pendingQueue.push_back(std::move(job));
  }
  m_asyncSave->cv.notify_one();
  return kdl::void_success;
}

Result<void> Map::autosaveToAsync(
  const std::filesystem::path& mapPath, const size_t maxBackups)
{
  if (!mapPath.is_absolute())
  {
    return Error{"Path must be absolute"};
  }

  if (hasPendingSave())
  {
    return kdl::void_success;
  }

  auto job = AsyncSaveState::PendingJob{
    AsyncSaveState::Kind::Autosave,
    mapPath,
    std::max<size_t>(1u, maxBackups),
    m_modificationCount,
    std::chrono::steady_clock::now(),
    gatherSerializedMap()};

  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    m_asyncSave->ensureStartedLocked();
    m_asyncSave->pendingQueue.push_back(std::move(job));
  }
  m_asyncSave->cv.notify_one();
  return kdl::void_success;
}

bool Map::hasPendingSave() const
{
  if (!m_asyncSave)
  {
    return false;
  }
  auto lock = std::unique_lock{m_asyncSave->mutex};
  return m_asyncSave->inFlight || !m_asyncSave->pendingQueue.empty();
}

void Map::processCompletedSaves()
{
  (void)drainCompletedSaves();
}

void Map::waitForPendingSavesOnly() const
{
  if (!m_asyncSave)
  {
    return;
  }
  if (
    std::this_thread::get_id()
    == m_asyncSave->workerThreadId.load(std::memory_order_relaxed))
  {
    return;
  }
  auto lock = std::unique_lock{m_asyncSave->mutex};
  m_asyncSave->idleCv.wait(lock, [this]() {
    return m_asyncSave->pendingQueue.empty() && !m_asyncSave->inFlight;
  });
}

Result<void> Map::waitForPendingSaves()
{
  if (!m_asyncSave)
  {
    return kdl::void_success;
  }

  waitForPendingSavesOnly();
  return drainCompletedSaves();
}

Result<void> Map::drainCompletedSaves()
{
  if (!m_asyncSave)
  {
    return kdl::void_success;
  }

  auto completed = std::deque<AsyncSaveState::CompletedJob>{};
  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    completed.swap(m_asyncSave->completedQueue);
  }

  Result<void> lastPrimaryOrSaveToResult = kdl::void_success;
  for (auto& job : completed)
  {
    for (const auto& msg : job.debugLogs)
    {
      m_logger.debug() << msg;
    }
    if (!job.infoLog.empty())
    {
      m_logger.info() << job.infoLog;
    }
    if (!job.errorLog.empty())
    {
      m_logger.error() << job.errorLog;
    }

    if (job.kind == AsyncSaveState::Kind::PrimarySave)
    {
      if (job.result)
      {
        m_lastSaveModificationCount = job.savedModificationCount;
        setPath(job.path);
        modificationStateDidChangeNotifier();
        mapWasSavedNotifier();
        m_logger.info() << "Saved " << job.path << " in " << job.elapsedMs.count()
                        << "ms";
        lastPrimaryOrSaveToResult = kdl::void_success;
      }
      else
      {
        if (m_lastSaveModificationCount == m_modificationCount && job.path == m_path)
        {
          m_lastSaveModificationCount = std::numeric_limits<size_t>::max();
        }
        modificationStateDidChangeNotifier();
        mapSaveFailedNotifier(job.path, std::get<Error>(job.result.error()));
        lastPrimaryOrSaveToResult = job.result;
      }
    }
    else if (job.kind == AsyncSaveState::Kind::SaveTo)
    {
      lastPrimaryOrSaveToResult = job.result;
    }
  }

  return lastPrimaryOrSaveToResult;
}

void Map::setOnSaveCompletedCallback(std::function<void()> callback)
{
  if (m_asyncSave)
  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    m_asyncSave->onCompletedCallback = std::move(callback);
  }
}

void Map::setSaveWriterForTesting(SaveWriterFn writer)
{
  if (m_asyncSave)
  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    m_asyncSave->testWriter = std::move(writer);
  }
}

Result<void> Map::exportAs(const ExportOptions& options) const
{
  waitForPendingSavesOnly();

  return std::visit(
    kdl::overload(
      [&](const ObjExportOptions& objOptions) {
        return fs::Disk::withOutputStream(objOptions.exportPath, [&](auto& objStream) {
          const auto mtlPath = kdl::path_replace_extension(objOptions.exportPath, ".mtl");
          return fs::Disk::withOutputStream(mtlPath, [&](auto& mtlStream) {
            // engines with their own OBJ convention get files they can read back
            auto writer = NodeWriter{
              *m_worldNode,
              std::make_unique<ObjSerializer>(
                objStream,
                mtlStream,
                mtlPath.filename().string(),
                objOptions,
                m_gameInfo.gameConfig.entityConfig.modelConvention,
                m_gameInfo.gameConfig.materialConfig.root)};
            writer.setExporting(true);
            writer.writeMap(m_taskManager);
          });
        });
      },
      [&](const MapExportOptions& mapOptions) {
        return fs::Disk::withOutputStream(mapOptions.exportPath, [&](auto& stream) {
          auto writer = NodeWriter{*m_worldNode, stream};
          writer.setExporting(true);
          writer.setStripTbProperties(mapOptions.stripTbProperties);
          writer.setStripEntityPattern(mapOptions.stripEntityPattern);
          writer.setEntityToAdd(mapOptions.entityToAdd);
          writer.writeMap(m_taskManager);
        });
      }),
    options);
}

bool Map::persistent() const
{
  return m_path.is_absolute() && fs::Disk::pathInfo(m_path) == fs::PathInfo::File;
}

std::string Map::filename() const
{
  return m_path.empty() ? "" : m_path.filename().string();
}

const std::filesystem::path& Map::path() const
{
  return m_path;
}

bool Map::modified() const
{
  return m_modificationCount != m_lastSaveModificationCount;
}

size_t Map::modificationCount() const
{
  return m_modificationCount;
}

void Map::incModificationCount(const size_t delta)
{
  m_modificationCount += delta;
  modificationStateDidChangeNotifier();
}

void Map::decModificationCount(const size_t delta)
{
  contract_pre(m_modificationCount >= delta);

  m_modificationCount -= delta;
  modificationStateDidChangeNotifier();
}

void Map::setPath(const std::filesystem::path& path)
{
  m_path = path;
}

void Map::setLastSaveModificationCount()
{
  m_lastSaveModificationCount = m_modificationCount;
  modificationStateDidChangeNotifier();
}

void Map::clearModificationCount()
{
  m_lastSaveModificationCount = m_modificationCount = 0;
  modificationStateDidChangeNotifier();
}

const Selection& Map::selection() const
{
  return m_selection;
}

const vm::bbox3d Map::referenceBounds() const
{
  if (const auto bounds = selectionBounds())
  {
    return *bounds;
  }
  if (const auto bounds = lastSelectionBounds())
  {
    return *bounds;
  }
  return vm::bbox3d{16.0};
}

const std::optional<vm::bbox3d>& Map::lastSelectionBounds() const
{
  return m_lastSelectionBounds;
}

const std::optional<vm::bbox3d>& Map::selectionBounds() const
{
  if (m_dragPreviewTransform)
  {
    // the selection is not really moving during a picture-only drag, so report the
    // drag-start box through the preview transform; guides, size labels and the Scale
    // and Shear handles then follow the moving picture.
    m_dragPreviewBounds = m_dragPreviewStartBounds.transform(*m_dragPreviewTransform);
    return m_dragPreviewBounds;
  }
  if (!m_cachedSelectionBounds && selection().hasNodes())
  {
    m_cachedSelectionBounds = computeLogicalBounds(selection().nodes);
  }
  return m_cachedSelectionBounds;
}

void Map::beginDragPreview()
{
  if (const auto& bounds = selectionBounds())
  {
    m_dragPreviewStartBounds = *bounds;
    m_dragPreviewTransform = vm::mat4x4d::identity();
    dragPreviewDidChangeNotifier();
  }
}

void Map::updateDragPreview(const vm::mat4x4d& transform)
{
  if (!m_dragPreviewTransform)
  {
    return;
  }
  m_dragPreviewTransform = transform;
}

void Map::endDragPreview()
{
  const bool wasActive = m_dragPreviewTransform.has_value();
  m_dragPreviewTransform = std::nullopt;
  m_dragPreviewBounds = std::nullopt;
  if (wasActive)
  {
    dragPreviewDidChangeNotifier();
  }
}

const std::optional<vm::mat4x4d>& Map::dragPreviewTransform() const
{
  return m_dragPreviewTransform;
}


void Map::registerSmartTags()
{
  m_tagManager->clearSmartTags();
  m_tagManager->registerSmartTags(gameInfo().gameConfig.smartTags);
}

void Map::initializeAllNodeTags()
{
  m_worldNode->accept(makeInitializeNodeTagsVisitor(*m_tagManager));
}

void Map::initializeNodeTags(const std::vector<Node*>& nodes)
{
  Node::visitAll(nodes, makeInitializeNodeTagsVisitor(*m_tagManager));
}

void Map::clearNodeTags(const std::vector<Node*>& nodes)
{
  Node::visitAll(nodes, makeClearNodeTagsVisitor());
}

void Map::updateNodeTags(const std::vector<Node*>& nodes)
{
  for (auto* node : nodes)
  {
    node->updateTags(*m_tagManager);
  }
}

void Map::updateFaceTags(const std::vector<BrushFaceHandle>& faceHandles)
{
  for (const auto& faceHandle : faceHandles)
  {
    BrushNode* node = faceHandle.node();
    node->updateFaceTags(faceHandle.faceIndex(), *m_tagManager);
  }
}

void Map::updateAllFaceTags()
{
  m_worldNode->accept(kdl::overload(
    [](auto&& thisLambda, WorldNode& worldNode) { worldNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, LayerNode& layerNode) { layerNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, GroupNode& groupNode) { groupNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, EntityNode& entityNode) {
      entityNode.visitChildren(thisLambda);
    },
    [&](BrushNode& brushNode) { brushNode.initializeTags(*m_tagManager); },
    [](PatchNode&) {}));
}

void Map::updateFaceTagsAfterResourcesWhereProcessed(
  const std::vector<gl::ResourceId>& resourceIds)
{
  // Some textures contain embedded default values for surface flags and such, so we
  // must update the face tags after the resources have been processed.

  const auto materials = m_materialManager->findMaterialsByTextureResourceId(resourceIds);
  const auto materialSet =
    std::unordered_set<const gl::Material*>{materials.begin(), materials.end()};

  worldNode().accept(kdl::overload(
    [](auto&& thisLambda, WorldNode& worldNode) { worldNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, LayerNode& layerNode) { layerNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, GroupNode& groupNode) { groupNode.visitChildren(thisLambda); },
    [](auto&& thisLambda, EntityNode& entityNode) {
      entityNode.visitChildren(thisLambda);
    },
    [&](BrushNode& brushNode) {
      const auto& faces = brushNode.brush().faces();
      for (size_t i = 0; i < faces.size(); ++i)
      {
        {
          const auto& face = faces[i];
          if (materialSet.contains(face.material()))
          {
            brushNode.updateFaceTags(i, *m_tagManager);
            brushNode.invalidateSerializedCache();
          }
        }
      }
    },
    [](PatchNode&) {}));
}

void Map::registerValidators()
{
  m_worldNode->registerValidator(std::make_unique<MissingClassnameValidator>());
  m_worldNode->registerValidator(std::make_unique<MissingDefinitionValidator>());
  m_worldNode->registerValidator(std::make_unique<MissingModValidator>(*this));
  m_worldNode->registerValidator(std::make_unique<EmptyGroupValidator>());
  m_worldNode->registerValidator(std::make_unique<EmptyBrushEntityValidator>());
  m_worldNode->registerValidator(std::make_unique<PointEntityWithBrushesValidator>());

  // with unique entity names, every entity is a link target, referenced or not
  const auto& naming = m_worldNode->entityPropertyConfig().naming;
  m_worldNode->registerValidator(std::make_unique<LinkSourceValidator>(
    *m_entityLinkManager,
    naming ? std::vector<std::string>{naming->nameKey} : std::vector<std::string>{}));
  m_worldNode->registerValidator(
    std::make_unique<LinkTargetValidator>(*m_entityLinkManager));
  if (m_worldNode->entityPropertyConfig().rotationPolicy == EntityRotationPolicy::IdTech4)
  {
    m_worldNode->registerValidator(std::make_unique<NonIntegerVerticesValidator>(
      "id Tech 4's dmap welds vertices on a 1/32 grid and leaves cracks where many faces "
      "meet at an off-grid vertex"));
  }
  else
  {
    m_worldNode->registerValidator(std::make_unique<NonIntegerVerticesValidator>());
  }
  m_worldNode->registerValidator(std::make_unique<MixedBrushContentsValidator>());
  m_worldNode->registerValidator(std::make_unique<WorldBoundsValidator>(worldBounds()));
  m_worldNode->registerValidator(std::make_unique<SoftMapBoundsValidator>(*this));
  m_worldNode->registerValidator(std::make_unique<EmptyPropertyKeyValidator>());
  m_worldNode->registerValidator(std::make_unique<EmptyPropertyValueValidator>());
  m_worldNode->registerValidator(
    std::make_unique<LongPropertyKeyValidator>(gameInfo().gameConfig.maxPropertyLength));
  m_worldNode->registerValidator(std::make_unique<LongPropertyValueValidator>(
    gameInfo().gameConfig.maxPropertyLength));
  m_worldNode->registerValidator(
    std::make_unique<PropertyKeyWithDoubleQuotationMarksValidator>());
  m_worldNode->registerValidator(
    std::make_unique<PropertyValueWithDoubleQuotationMarksValidator>());
  m_worldNode->registerValidator(std::make_unique<WorldNodePathSeparatorValidator>());
  m_worldNode->registerValidator(std::make_unique<InvalidUvScaleValidator>());

  if (naming)
  {
    m_worldNode->registerValidator(
      std::make_unique<DuplicateEntityNameValidator>(*this, *naming));
    if (naming->brushEntityModelKey)
    {
      m_worldNode->registerValidator(
        std::make_unique<BrushEntityModelValidator>(*naming));
    }
  }

  if (m_worldNode->entityPropertyConfig().rotationPolicy == EntityRotationPolicy::IdTech4)
  {
    m_worldNode->registerValidator(std::make_unique<EntityRotationKeyValidator>());
    m_worldNode->registerValidator(std::make_unique<NearlyCoplanarFacesValidator>());
  }
}

void Map::setIssueHidden(const Issue& issue, const bool hidden)
{
  if (issue.hidden() != hidden)
  {
    issue.node().setIssueHidden(issue.type(), hidden);
  }
}

void Map::invalidateEntityNameCollisions(
  const std::vector<Node*>& nodes, const bool recurse)
{
  const auto& naming = m_worldNode->entityPropertyConfig().naming;
  if (!naming)
  {
    return;
  }

  // the issues of an entity depend on the other entities with its name
  const auto invalidateNameHolders = [&](const EntityNodeBase& entityNode) {
    if (const auto* name = entityNode.entity().property(naming->nameKey);
        name && !name->empty())
    {
      for (const auto* nameHolder : findEntitiesWithName(*this, *name))
      {
        nameHolder->invalidateIssues();
      }
    }
  };

  Node::visitAll(
    nodes,
    kdl::overload(
      [&](auto&& thisLambda, WorldNode& worldNode) {
        invalidateNameHolders(worldNode);
        if (recurse)
        {
          worldNode.visitChildren(thisLambda);
        }
      },
      [&](auto&& thisLambda, LayerNode& layerNode) {
        if (recurse)
        {
          layerNode.visitChildren(thisLambda);
        }
      },
      [&](auto&& thisLambda, GroupNode& groupNode) {
        if (recurse)
        {
          groupNode.visitChildren(thisLambda);
        }
      },
      [&](EntityNode& entityNode) { invalidateNameHolders(entityNode); },
      [](BrushNode&) {},
      [](PatchNode&) {}));
}


void Map::loadAssets()
{
  loadEntityDefinitions();
  setEntityDefinitions();
  setEntityModels();
  refreshMaterialFileSystems();
  loadMaterials();
  setMaterials();
}

void Map::clearAssets()
{
  clearEntityDefinitions();
  clearEntityModels();
  clearMaterials();
}

void Map::loadEntityDefinitions()
{
  if (const auto spec = entityDefinitionFile(*this))
  {
    const auto& gameConfig = gameInfo().gameConfig;

    const auto path =
      findEntityDefinitionFile(gameConfig, *spec, externalSearchPaths(*this));
    const auto& defaultColor = gameConfig.entityConfig.defaultColor;
    auto status = SimpleParserStatus{logger()};

    mdl::loadEntityDefinitions(path, defaultColor, status)
      | kdl::transform([&](auto entityDefinitions) {
          logger().info() << fmt::format(
            "Loaded entity definition file {}", path.filename());

          addOrSetDefaultEntityLinkProperties(entityDefinitions);
          addOrConvertOriginProperties(entityDefinitions);

          entityDefinitionManager().setDefinitions(std::move(entityDefinitions));
        })
      | kdl::transform_error([&](auto e) {
          switch (spec->type)
          {
          case EntityDefinitionFileSpec::Type::Builtin:
            logger().error() << "Could not load builtin entity definition file '"
                             << spec->path << "': " << e.msg;
            break;
          case EntityDefinitionFileSpec::Type::External:
            logger().error() << "Could not load external entity definition file '"
                             << spec->path << "': " << e.msg;
            break;
          }
        });
  }
  else
  {
    entityDefinitionManager().clear();
  }
}

void Map::clearEntityDefinitions()
{
  unsetEntityDefinitions();
  m_entityDefinitionManager->clear();
}

void Map::reloadShaders()
{
  // Every path that loads the material collections parses the material scripts at most
  // once, here, after the game file system is set up or refreshed. The entity models,
  // the material collections and the light editor read the same shaders.
  auto loadedShaders =
    loadShaderFiles(
      *m_gameFileSystem, gameInfo().gameConfig.materialConfig, m_taskManager, m_logger)
    | kdl::transform([&](auto loaded) {
        m_logger.info() << "Found " << loaded.shaders.size() << " shaders";
        return loaded;
      })
    | kdl::if_error(
      [&](const auto& e) { m_logger.error() << "Failed to reload shaders: " << e.msg; })
    | kdl::value_or(LoadedShaders{});

  m_entityModelManager->setShaders(
    std::make_shared<const IndexedShaders>(std::move(loadedShaders)));
}

void Map::reloadMaterials()
{
  clearMaterials();
  refreshMaterialFileSystems();
  loadMaterials();
}

bool Map::tryReloadSingleMaterial(
  const std::filesystem::path& mtrPath,
  const std::string& declPath,
  const std::optional<std::filesystem::path>& movedFromMtrPath)
{
  const auto& materialConfig = gameInfo().gameConfig.materialConfig;
  if (
    materialConfig.shaderSearchPath.empty()
    || kdl::path_to_lower(mtrPath.extension()) != ".mtr")
  {
    return false;
  }

  refreshMaterialFileSystems();

  const auto relMtrPath = materialConfig.shaderSearchPath / mtrPath.filename();
  if (m_gameFileSystem->pathInfo(relMtrPath) != fs::PathInfo::File)
  {
    return false;
  }

  auto ec = std::error_code{};
  const auto absRes = m_gameFileSystem->makeAbsolute(relMtrPath);
  if (
    absRes.is_error()
    || !std::filesystem::equivalent(absRes.value(), mtrPath, ec) || ec)
  {
    return false;
  }

  const auto fileRes = m_gameFileSystem->openFile(relMtrPath);
  if (fileRes.is_error())
  {
    return false;
  }

  auto bufferedReader = fileRes.value()->reader().buffer();
  auto status = SimpleParserStatus{m_logger, relMtrPath.string()};
  auto parser = Doom3MaterialParser{bufferedReader.stringView()};
  auto parsedShaders = parser.parse(status);

  const auto canonicalTarget = canonicalIdTech4MaterialName(declPath);
  auto updatedShader = std::optional<Quake3Shader>{};
  for (auto& shader : parsedShaders)
  {
    if (
      canonicalIdTech4MaterialName(shader.shaderPath.generic_string()) == canonicalTarget)
    {
      shader.declFile = relMtrPath;
      updatedShader = std::move(shader);
      break;
    }
  }

  if (
    !updatedShader || updatedShader->unterminated
    || !updatedShader->referencedTables.empty()
    || !kdl::path_has_prefix(updatedShader->shaderPath, materialConfig.root))
  {
    return false;
  }

  const auto oldShaders = m_entityModelManager->shaders();
  const auto* existingShader = oldShaders->findShader(updatedShader->shaderPath);
  const auto movedFromRelPath =
    movedFromMtrPath.has_value()
      ? std::optional<std::filesystem::path>{
          materialConfig.shaderSearchPath / movedFromMtrPath->filename()}
      : std::nullopt;

  // Respect Doom 3 first-file-wins precedence when another earlier .mtr file defines
  // this material.
  if (existingShader && !existingShader->declFile.empty())
  {
    const auto existingDeclLower = kdl::path_to_lower(existingShader->declFile);
    const auto newDeclLower = kdl::path_to_lower(relMtrPath);
    const auto wasFromMovedFile =
      movedFromRelPath.has_value()
      && existingDeclLower == kdl::path_to_lower(*movedFromRelPath);
    if (!wasFromMovedFile && existingDeclLower < newDeclLower)
    {
      return false;
    }
  }

  auto nextShaderVec = oldShaders->shaders();
  const auto targetPathLower = kdl::path_to_lower(updatedShader->shaderPath);
  auto replacedShader = false;
  for (auto& shader : nextShaderVec)
  {
    if (kdl::path_to_lower(shader.shaderPath) == targetPathLower)
    {
      shader = *updatedShader;
      replacedShader = true;
      break;
    }
  }
  if (!replacedShader)
  {
    const auto insertPos = std::ranges::upper_bound(
      nextShaderVec, updatedShader->shaderPath, std::less{}, &Quake3Shader::shaderPath);
    nextShaderVec.insert(insertPos, *updatedShader);
  }

  auto loadedShaders = LoadedShaders{
    .shaders = std::move(nextShaderVec),
    .fileCount = oldShaders->fileCount(),
    .unterminatedCount = oldShaders->unterminatedCount(),
  };
  auto nextIndexedShaders =
    std::make_shared<const IndexedShaders>(std::move(loadedShaders));

  auto newMaterialRes = loadMaterial(
    *m_gameFileSystem,
    materialConfig,
    updatedShader->shaderPath,
    makeCreateResource<gl::TextureResource>(m_resourceManager),
    *nextIndexedShaders,
    std::nullopt);
  if (newMaterialRes.is_error())
  {
    return false;
  }

  auto newMaterial = std::move(newMaterialRes).value();
  const auto materialName = newMaterial.name();
  const auto* existingMaterial = m_materialManager->material(materialName);
  if (existingMaterial && existingMaterial->collectionName() != newMaterial.collectionName())
  {
    return false;
  }

  const auto suppressReload = kdl::set_temp{m_suppressMaterialCollectionsReload, true};
  const auto notifyMaterialCollections = NotifyBeforeAndAfter{
    materialCollectionsWillChangeNotifier, materialCollectionsDidChangeNotifier};

  m_entityModelManager->setShaders(std::move(nextIndexedShaders));

  clearHotspotDragCache();
  m_tagManager->invalidateCache();

  const gl::Material* updatedMaterial = nullptr;
  if (existingMaterial)
  {
    updatedMaterial = m_materialManager->replaceMaterialInPlace(std::move(newMaterial));
  }
  else
  {
    unsetMaterials();
    updatedMaterial = m_materialManager->insertMaterial(std::move(newMaterial));
    setMaterials();
  }

  if (updatedMaterial && updatedMaterial->usageCount() > 0u)
  {
    m_worldNode->accept(kdl::overload(
      [](auto&& thisLambda, WorldNode& worldNode) {
        worldNode.visitChildren(thisLambda);
      },
      [](auto&& thisLambda, LayerNode& layerNode) {
        layerNode.visitChildren(thisLambda);
      },
      [](auto&& thisLambda, GroupNode& groupNode) {
        groupNode.visitChildren(thisLambda);
      },
      [](auto&& thisLambda, EntityNode& entityNode) {
        entityNode.visitChildren(thisLambda);
      },
      [&](BrushNode& brushNode) {
        const auto& faces = brushNode.brush().faces();
        const auto usesUpdated = std::ranges::any_of(
          faces, [&](const auto& face) { return face.material() == updatedMaterial; });
        if (usesUpdated)
        {
          brushNode.initializeTags(*m_tagManager);
        }
      },
      [](PatchNode&) {}));
  }

  m_selection.invalidateFaceSummary();
  return true;
}

void Map::refreshMaterialFileSystems()
{
  if (const auto* wadStr = m_worldNode->entity().property(EntityPropertyKeys::Wad))
  {
    const auto searchPaths = std::vector<std::filesystem::path>{
      path().parent_path(),              // relative to the map file
      gamePath(),                        // relative to game path
      environmentConfig().appFolderPath, // relative to the application
    };

    const auto wadPaths = splitWadProperty(*wadStr)
                          | std::views::transform([](const auto& pathStr) {
                              return std::filesystem::path{pathStr};
                            })
                          | kdl::ranges::to<std::vector>();
    m_gameFileSystem->reloadWads(
      gameInfo().gameConfig.materialConfig.root, searchPaths, wadPaths, logger());
  }

  // rescans the loose-file search path mounts (e.g. reloadWads above only replaces the
  // wad mounts, it doesn't pick up files added to or removed from disk directories)
  m_gameFileSystem->reload() | kdl::transform_error([&](auto e) {
    m_logger.error() << "Could not reload game file systems: " + e.msg;
  });
}

void Map::loadMaterials()
{
  m_materialManager->clear();

  loadMaterialCollections(
    *m_gameFileSystem,
    gameInfo().gameConfig.materialConfig,
    *m_entityModelManager->shaders(),
    makeCreateResource<gl::TextureResource>(m_resourceManager),
    m_logger)
    | kdl::transform([&](auto materialCollections) {
        m_materialManager->setMaterialCollections(std::move(materialCollections));
      })
    | kdl::transform_error([&](auto e) {
        m_logger.error() << "Could not reload material collections: " + e.msg;
      });
}

void Map::clearMaterials()
{
  unsetMaterials();
  materialManager().clear();
}

void Map::setMaterials()
{
  std::unordered_map<std::string_view, gl::Material*> materialCache;
  m_worldNode->accept(makeSetMaterialsVisitor(*m_materialManager, materialCache));
  materialUsageCountsDidChangeNotifier();
}

void Map::setMaterials(const std::vector<Node*>& nodes)
{
  std::unordered_map<std::string_view, gl::Material*> materialCache;
  Node::visitAll(nodes, makeSetMaterialsVisitor(*m_materialManager, materialCache));
  materialUsageCountsDidChangeNotifier();
}

void Map::setMaterials(const std::vector<BrushFaceHandle>& faceHandles)
{
  for (const auto& faceHandle : faceHandles)
  {
    BrushNode* node = faceHandle.node();
    const BrushFace& face = faceHandle.face();
    auto* material = m_materialManager->material(face.materialName());
    node->setFaceMaterial(faceHandle.faceIndex(), material);
  }
  materialUsageCountsDidChangeNotifier();
}

void Map::unsetMaterials()
{
  m_worldNode->accept(makeUnsetMaterialsVisitor());
  materialUsageCountsDidChangeNotifier();
}

void Map::unsetMaterials(const std::vector<Node*>& nodes)
{
  Node::visitAll(nodes, makeUnsetMaterialsVisitor());
  materialUsageCountsDidChangeNotifier();
}

void Map::setEntityDefinitions()
{
  m_worldNode->accept(makeSetEntityDefinitionsVisitor(*m_entityDefinitionManager));
}

void Map::setEntityDefinitions(const std::vector<Node*>& nodes)
{
  Node::visitAll(nodes, makeSetEntityDefinitionsVisitor(*m_entityDefinitionManager));
}

void Map::unsetEntityDefinitions()
{
  m_worldNode->accept(makeUnsetEntityDefinitionsVisitor());
}

void Map::unsetEntityDefinitions(const std::vector<Node*>& nodes)
{
  Node::visitAll(nodes, makeUnsetEntityDefinitionsVisitor());
}

void Map::clearEntityModels()
{
  unsetEntityModels();
  m_entityModelManager->clear();
}

void Map::setEntityModels()
{
  m_worldNode->accept(makeSetEntityModelsVisitor(*m_entityModelManager, logger()));
}

void Map::setEntityModels(const std::vector<Node*>& nodes)
{
  Node::visitAll(nodes, makeSetEntityModelsVisitor(*m_entityModelManager, logger()));
}

void Map::unsetEntityModels()
{
  m_worldNode->accept(makeUnsetEntityModelsVisitor());
}

void Map::unsetEntityModels(const std::vector<Node*>& nodes)
{
  Node::visitAll(nodes, makeUnsetEntityModelsVisitor());
}

void Map::updateGameSearchPaths()
{
  updateGameFileSystem();
}

void Map::updateGameFileSystem()
{
  mdl::updateGameFileSystem(
    *m_gameFileSystem,
    environmentConfig(),
    gameInfo(),
    gamePath(),
    searchPaths(*m_worldNode),
    logger());

  reloadShaders();
}

void Map::initializeNodeIndex()
{
  addToNodeIndex({&worldNode()}, true);
}

void Map::addToNodeIndex(const std::vector<Node*>& nodes, const bool recurse)
{
  if (nodes.empty())
  {
    return;
  }

  if (recurse || nodes.size() > 16u)
  {
    m_nodeIndex->addNodes(nodes, recurse);
    if (m_entityNameIndex)
    {
      const auto addNames = [&](auto&& self, const std::vector<Node*>& list) -> void {
        for (auto* node : list)
        {
          if (auto* entityNode = dynamic_cast<EntityNodeBase*>(node))
          {
            m_entityNameIndex->addEntityNode(*entityNode);
          }
          if (recurse)
          {
            self(self, node->children());
          }
        }
      };
      addNames(addNames, nodes);
    }
    return;
  }

  for (auto* node : nodes)
  {
    m_nodeIndex->addNode(*node);
    if (auto* entityNode = dynamic_cast<EntityNodeBase*>(node);
        entityNode && m_entityNameIndex)
    {
      m_entityNameIndex->addEntityNode(*entityNode);
    }
  }
}

void Map::removeFromNodeIndex(const std::vector<Node*>& nodes, const bool recurse)
{
  if (nodes.empty())
  {
    return;
  }

  if (recurse || nodes.size() > 16u)
  {
    m_nodeIndex->removeNodes(nodes, recurse);
    if (m_entityNameIndex)
    {
      const auto removeNames = [&](auto&& self, const std::vector<Node*>& list) -> void {
        for (auto* node : list)
        {
          if (auto* entityNode = dynamic_cast<EntityNodeBase*>(node))
          {
            m_entityNameIndex->removeEntityNode(*entityNode);
          }
          if (recurse)
          {
            self(self, node->children());
          }
        }
      };
      removeNames(removeNames, nodes);
    }
    return;
  }

  for (auto* node : nodes)
  {
    m_nodeIndex->removeNode(*node);
    if (auto* entityNode = dynamic_cast<EntityNodeBase*>(node);
        entityNode && m_entityNameIndex)
    {
      m_entityNameIndex->removeEntityNode(*entityNode);
    }
  }
}

void Map::initializeEntityLinks()
{
  addEntityLinks({&worldNode()}, true);
}

void Map::clearEntityLinks()
{
  m_entityLinkManager->clear();
}

void Map::addEntityLinks(const std::vector<Node*>& nodes, const bool recurse)
{
  for (auto* node : nodes)
  {
    node->accept(kdl::overload(
      [&](WorldNode& worldNode) { m_entityLinkManager->addEntityNode(worldNode); },
      [](LayerNode&) {},
      [](GroupNode&) {},
      [&](EntityNode& entityNode) { m_entityLinkManager->addEntityNode(entityNode); },
      [](BrushNode&) {},
      [](PatchNode&) {}));

    if (recurse)
    {
      addEntityLinks(node->children(), true);
    }
  }
}

void Map::removeEntityLinks(const std::vector<Node*>& nodes, const bool recurse)
{
  for (auto* node : nodes)
  {
    node->accept(kdl::overload(
      [&](WorldNode& worldNode) { m_entityLinkManager->removeEntityNode(worldNode); },
      [](LayerNode&) {},
      [](GroupNode&) {},
      [&](EntityNode& entityNode) { m_entityLinkManager->removeEntityNode(entityNode); },
      [](BrushNode&) {},
      [](PatchNode&) {}));


    if (recurse)
    {
      removeEntityLinks(node->children(), true);
    }
  }
}

bool Map::canUndoCommand() const
{
  return m_commandProcessor->undoCommandName() != nullptr;
}

bool Map::canRedoCommand() const
{
  return m_commandProcessor->redoCommandName() != nullptr;
}

const std::string* Map::undoCommandName() const
{
  return m_commandProcessor->undoCommandName();
}

const std::string* Map::redoCommandName() const
{
  return m_commandProcessor->redoCommandName();
}

void Map::undoCommand()
{
  m_commandProcessor->undo();
  updateLinkedGroups(*this);

  // Undo/redo in the repeat system is not supported for now, so just clear the repeat
  // stack
  m_repeatStack->clear();
}

void Map::discardLastUndoCommand()
{
  m_commandProcessor->undoAndDiscard();
  updateLinkedGroups(*this);
}

void Map::redoCommand()
{
  m_commandProcessor->redo();
  updateLinkedGroups(*this);

  // Undo/redo in the repeat system is not supported for now, so just clear the repeat
  // stack
  m_repeatStack->clear();
}

bool Map::isCommandCollationEnabled() const
{
  return m_commandProcessor->isCollationEnabled();
}

void Map::setIsCommandCollationEnabled(const bool isCommandCollationEnabled)
{
  m_commandProcessor->setIsCollationEnabled(isCommandCollationEnabled);
}

void Map::pushRepeatableCommand(RepeatableCommand command)
{
  m_repeatStack->push(std::move(command));
}

bool Map::canRepeatCommands() const
{
  return m_repeatStack->size() > 0u;
}

void Map::repeatCommands()
{
  m_repeatStack->repeat();
}

void Map::clearRepeatableCommands()
{
  m_repeatStack->clear();
}

bool Map::lookupHotspotDragFits(
  const BrushNode* brushNode,
  const uint64_t geometryId,
  std::vector<std::optional<HotspotFittedFaceRecord>>& outRecords) const
{
  if (
    !m_hotspotDragCache || !m_editorContext || !m_editorContext->hotspotDragInProgress()
    || !brushNode || geometryId == 0u)
  {
    return false;
  }
  std::scoped_lock lock{m_hotspotDragCache->mutex};
  const auto it = m_hotspotDragCache->entries.find(brushNode);
  if (it == m_hotspotDragCache->entries.end())
  {
    return false;
  }
  if (it->second.baseId == geometryId)
  {
    outRecords = it->second.baseRecords;
    return true;
  }
  if (it->second.latestId == geometryId)
  {
    outRecords = it->second.latestRecords;
    return true;
  }
  return false;
}

void Map::storeHotspotDragFits(
  const BrushNode* brushNode,
  const uint64_t geometryId,
  std::vector<std::optional<HotspotFittedFaceRecord>> records)
{
  if (
    !m_hotspotDragCache || !m_editorContext || !m_editorContext->hotspotDragInProgress()
    || !brushNode || geometryId == 0u)
  {
    return;
  }
  std::scoped_lock lock{m_hotspotDragCache->mutex};
  auto& entry = m_hotspotDragCache->entries[brushNode];
  if (entry.baseId == 0u)
  {
    entry.baseId = geometryId;
    entry.baseRecords = std::move(records);
    entry.latestId = 0u;
    entry.latestRecords.clear();
  }
  else if (entry.baseId == geometryId)
  {
    entry.baseRecords = std::move(records);
  }
  else
  {
    entry.latestId = geometryId;
    entry.latestRecords = std::move(records);
  }
}

void Map::markHotspotDragBrushEdited(BrushNode* brushNode)
{
  if (
    !m_hotspotDragCache || !m_editorContext || !m_editorContext->hotspotDragInProgress()
    || !brushNode)
  {
    return;
  }
  std::scoped_lock lock{m_hotspotDragCache->mutex};
  m_hotspotDragCache->editedBrushes.insert(brushNode);
}

void Map::clearHotspotDragCache()
{
  if (!m_hotspotDragCache)
  {
    return;
  }
  std::scoped_lock lock{m_hotspotDragCache->mutex};
  m_hotspotDragCache->entries.clear();
  m_hotspotDragCache->editedBrushes.clear();
}

void Map::startTransaction(std::string name, const TransactionScope scope)
{
  logger().debug() << "Starting transaction '" + name + "'";
  m_transactionScopeStack.push_back(scope);
  if (scope == TransactionScope::LongRunning)
  {
    if (!m_hotspotDragCache)
    {
      m_hotspotDragCache = std::make_unique<HotspotDragCache>();
    }
    m_editorContext->setHotspotDragInProgress(true);
  }
  m_commandProcessor->startTransaction(std::move(name), scope);
  m_repeatStack->startTransaction();
}

void Map::rollbackTransaction()
{
  logger().debug() << "Rolling back transaction";
  m_commandProcessor->rollbackTransaction();
  m_repeatStack->rollbackTransaction();
}

bool Map::commitTransaction()
{
  logger().debug() << "Committing transaction";

  bool shouldRefitAllSelectedAtRelease = false;
  auto editedHotspotBrushes = std::vector<BrushNode*>{};
  bool leavingLongRunning = false;
  std::optional<TransactionScope> poppedScope;
  if (!m_transactionScopeStack.empty())
  {
    poppedScope = m_transactionScopeStack.back();
    m_transactionScopeStack.pop_back();
    if (*poppedScope == TransactionScope::LongRunning)
    {
      const bool stillLongRunning = std::ranges::any_of(
        m_transactionScopeStack,
        [](const auto s) { return s == TransactionScope::LongRunning; });
      if (!stillLongRunning)
      {
        leavingLongRunning = true;
        shouldRefitAllSelectedAtRelease =
          m_editorContext->hotspotGeometryEditedDuringDrag();
        if (!shouldRefitAllSelectedAtRelease && m_hotspotDragCache)
        {
          std::scoped_lock lock{m_hotspotDragCache->mutex};
          editedHotspotBrushes.assign(
            m_hotspotDragCache->editedBrushes.begin(),
            m_hotspotDragCache->editedBrushes.end());
        }
        m_editorContext->setHotspotDragInProgress(false);
        clearHotspotDragCache();
      }
    }
  }

  if (shouldRefitAllSelectedAtRelease)
  {
    refitSelectedHotspotFittedFaces(*this);
  }
  else if (!editedHotspotBrushes.empty())
  {
    refitHotspotFittedFaces(*this, editedHotspotBrushes);
  }

  if (!updateLinkedGroups(*this))
  {
    if (poppedScope.has_value())
    {
      m_transactionScopeStack.push_back(*poppedScope);
    }
    cancelTransaction();
    return false;
  }

  m_commandProcessor->commitTransaction();
  m_repeatStack->commitTransaction();
  if (leavingLongRunning && m_rebuildBrushVertexIndexOnTransactionEnd)
  {
    m_rebuildBrushVertexIndexOnTransactionEnd = false;
    m_brushVertexIndex->ensureBuilt(*m_worldNode);
  }
  return true;
}

void Map::cancelTransaction()
{
  logger().debug() << "Cancelling transaction";
  bool leavingLongRunning = false;
  if (!m_transactionScopeStack.empty())
  {
    m_transactionScopeStack.pop_back();
    const bool stillLongRunning = std::ranges::any_of(
      m_transactionScopeStack,
      [](const auto s) { return s == TransactionScope::LongRunning; });
    if (!stillLongRunning)
    {
      leavingLongRunning = true;
      m_editorContext->setHotspotDragInProgress(false);
      clearHotspotDragCache();
    }
  }
  m_commandProcessor->rollbackTransaction();
  m_repeatStack->rollbackTransaction();
  m_commandProcessor->commitTransaction();
  m_repeatStack->commitTransaction();
  if (leavingLongRunning && m_rebuildBrushVertexIndexOnTransactionEnd)
  {
    m_rebuildBrushVertexIndexOnTransactionEnd = false;
    m_brushVertexIndex->ensureBuilt(*m_worldNode);
  }
}

bool Map::isTransactionActive() const
{
  return m_commandProcessor->isTransactionActive();
}

bool Map::isCurrentDocumentStateObservable() const
{
  return m_commandProcessor->isCurrentDocumentStateObservable();
}

bool Map::throwExceptionDuringCommand()
{
  return executeAndStore(std::make_unique<ThrowExceptionCommand>());
}

bool Map::execute(std::unique_ptr<Command>&& command)
{
  return m_commandProcessor->execute(std::move(command));
}

bool Map::executeAndStore(std::unique_ptr<UndoableCommand>&& command)
{
  return m_commandProcessor->executeAndStore(std::move(command));
}

void Map::connectObservers()
{
  if (!m_hotspotDragCache)
  {
    m_hotspotDragCache = std::make_unique<HotspotDragCache>();
  }
  m_notifierConnection += nodesWereAddedNotifier.connect(this, &Map::nodesWereAdded);
  m_notifierConnection +=
    nodesWillBeRemovedNotifier.connect(this, &Map::nodesWillBeRemoved);
  m_notifierConnection += nodesWereRemovedNotifier.connect(this, &Map::nodesWereRemoved);
  m_notifierConnection += nodesWillChangeNotifier.connect(this, &Map::nodesWillChange);
  m_notifierConnection += nodesDidChangeNotifier.connect(this, &Map::nodesDidChange);

  m_notifierConnection +=
    selectionDidChangeNotifier.connect(this, &Map::selectionDidChange);
  m_notifierConnection +=
    selectionWillChangeNotifier.connect(this, &Map::selectionWillChange);

  m_notifierConnection += materialCollectionsWillChangeNotifier.connect(
    this, &Map::materialCollectionsWillChange);
  m_notifierConnection += materialCollectionsDidChangeNotifier.connect(
    this, &Map::materialCollectionsDidChange);

  m_notifierConnection +=
    entityDefinitionsWillChangeNotifier.connect(this, &Map::entityDefinitionsWillChange);
  m_notifierConnection +=
    entityDefinitionsDidChangeNotifier.connect(this, &Map::entityDefinitionsDidChange);

  m_notifierConnection += modsWillChangeNotifier.connect(this, &Map::modsWillChange);
  m_notifierConnection += modsDidChangeNotifier.connect(this, &Map::modsDidChange);

  m_notifierConnection += m_editorContext->editorContextDidChangeNotifier.connect(
    editorContextDidChangeNotifier);

  m_notifierConnection += m_resourceManager.resourcesWereProcessedNotifier.connect(
    this, &Map::resourcesWereProcessed);
}

namespace
{
SelectionChange computeSelectionChangeForAddedNodes(const std::vector<Node*>& nodes)
{
  auto selectionChange = SelectionChange{};

  for (auto* node : nodes)
  {
    if (node->selected())
    {
      selectionChange.selectedNodes.push_back(node);
    }
    else if (auto* brushNode = dynamic_cast<BrushNode*>(node))
    {
      const auto& brush = brushNode->brush();
      for (size_t i = 0; i < brush.faceCount(); ++i)
      {
        if (brush.face(i).selected())
        {
          selectionChange.selectedBrushFaces.emplace_back(brushNode, i);
        }
      }
    }
    else if (auto* patchNode = dynamic_cast<PatchNode*>(node))
    {
      if (patchNode->faceSelected())
      {
        selectionChange.selectedPatchFaces.push_back(patchNode);
      }
    }
  }

  return selectionChange;
}

SelectionChange computeSelectionChangeForRemovedNodes(const std::vector<Node*>& nodes)
{
  auto selectionChange = SelectionChange{};

  for (auto* node : nodes)
  {
    if (node->selected())
    {
      selectionChange.deselectedNodes.push_back(node);
    }
    else if (auto* brushNode = dynamic_cast<BrushNode*>(node))
    {
      const auto& brush = brushNode->brush();
      for (size_t i = 0; i < brush.faceCount(); ++i)
      {
        if (brush.face(i).selected())
        {
          selectionChange.deselectedBrushFaces.emplace_back(brushNode, i);
        }
      }
    }
    else if (auto* patchNode = dynamic_cast<PatchNode*>(node))
    {
      if (patchNode->faceSelected())
      {
        selectionChange.deselectedPatchFaces.push_back(patchNode);
      }
    }
  }

  return selectionChange;
}

} // namespace

void Map::nodesWereAdded(const std::vector<Node*>& nodes)
{
  setHasPendingChanges(collectGroups(nodes), false);
  setEntityDefinitions(nodes);
  setEntityModels(nodes);
  setMaterials(nodes);
  initializeNodeTags(nodes);
  addToNodeIndex(nodes, true);
  invalidateEntityNameCollisions(nodes, true);
  addEntityLinks(nodes, true);
  m_brushVertexIndex->onNodesAdded(nodes);

  m_selection.update(computeSelectionChangeForAddedNodes(nodes));
  m_cachedSelectionBounds = std::nullopt;
}

void Map::nodesWillBeRemoved(const std::vector<Node*>& nodes)
{
  if (m_hotspotDragCache)
  {
    std::scoped_lock lock{m_hotspotDragCache->mutex};
    if (
      !m_hotspotDragCache->entries.empty()
      || !m_hotspotDragCache->editedBrushes.empty())
    {
      Node::visitAll(
        nodes,
        kdl::overload(
          [](auto&& self, WorldNode& w) { w.visitChildren(self); },
          [](auto&& self, LayerNode& l) { l.visitChildren(self); },
          [](auto&& self, GroupNode& g) { g.visitChildren(self); },
          [](auto&& self, EntityNode& e) { e.visitChildren(self); },
          [&](BrushNode& b) {
            m_hotspotDragCache->entries.erase(&b);
            m_hotspotDragCache->editedBrushes.erase(&b);
          },
          [](PatchNode&) {}));
    }
  }
  m_brushVertexIndex->onNodesWillBeRemoved(nodes);
  removeEntityLinks(nodes, true);
  invalidateEntityNameCollisions(nodes, true);
  removeFromNodeIndex(nodes, true);
  clearNodeTags(nodes);
}

void Map::nodesWereRemoved(const std::vector<Node*>& nodes)
{
  unsetEntityModels(nodes);
  unsetEntityDefinitions(nodes);
  unsetMaterials(nodes);

  m_selection.update(computeSelectionChangeForRemovedNodes(nodes));
  m_cachedSelectionBounds = std::nullopt;
}

void Map::nodesWillChange(const std::vector<Node*>& nodes)
{
  bool hasNonBrush = false;
  for (const auto* node : nodes)
  {
    if (dynamic_cast<const BrushNode*>(node) == nullptr)
    {
      hasNonBrush = true;
      break;
    }
  }

  if (hasNonBrush)
  {
    removeEntityLinks(nodes, false);
    invalidateEntityNameCollisions(nodes, false);
  }
  if (m_preserveNodeIndexDepth == 0u)
  {
    removeFromNodeIndex(nodes, false);
  }
  if (
    m_brushVertexIndex->isBuilt() && m_editorContext->hotspotDragInProgress()
    && nodes.size() > 256u)
  {
    m_brushVertexIndex->clear();
    m_rebuildBrushVertexIndexOnTransactionEnd = true;
  }
  else
  {
    m_brushVertexIndex->onNodesWillChange(nodes);
  }
  m_selection.willChangeNodes(nodes);
}

void Map::nodesDidChange(const std::vector<Node*>& nodes)
{
  for (auto* node : nodes)
  {
    node->invalidateSerializedCache();
    if (dynamic_cast<LayerNode*>(node) != nullptr)
    {
      m_worldNode->invalidateSerializedCache();
    }
  }

  bool hasNonBrush = false;
  std::vector<Node*> nodesNeedingMaterials;
  std::vector<BrushNode*> brushesNeedingTags;
  std::vector<Node*> nodesNeedingFullTags;
  bool anyMaterialUsageChanged = false;
  bool anyAffectsSelection = false;
  bool anySelectedFaceCountChanged = false;
  bool anyVisibilityFilterRelevantChange = false;

  for (auto* node : nodes)
  {
    if (auto* brushNode = dynamic_cast<BrushNode*>(node))
    {
      if (brushNode->consumeMaterialUsageChanged())
      {
        anyMaterialUsageChanged = true;
      }
      if (brushNode->needsMaterialResolve())
      {
        nodesNeedingMaterials.push_back(brushNode);
        anyVisibilityFilterRelevantChange = true;
      }
      if (brushNode->needsTagUpdate())
      {
        brushesNeedingTags.push_back(brushNode);
        anyVisibilityFilterRelevantChange = true;
      }
      if (
        brushNode->selected() || brushNode->parentSelected()
        || brushNode->hasSelectedFaces())
      {
        anyAffectsSelection = true;
        if (brushNode->lastFaceCountChanged())
        {
          anySelectedFaceCountChanged = true;
        }
      }
    }
    else
    {
      hasNonBrush = true;
      anyVisibilityFilterRelevantChange = true;
      nodesNeedingMaterials.push_back(node);
      nodesNeedingFullTags.push_back(node);
    }
  }

  m_lastNodesChangeAffectedVisibilityFilters = anyVisibilityFilterRelevantChange;

  if (hasNonBrush)
  {
    setEntityDefinitions(nodes);
    setEntityModels(nodes);
  }
  if (!nodesNeedingMaterials.empty())
  {
    setMaterials(nodesNeedingMaterials);
  }
  else if (anyMaterialUsageChanged)
  {
    materialUsageCountsDidChangeNotifier();
  }

  for (auto* brushNode : brushesNeedingTags)
  {
    brushNode->updateNeededFaceTags(*m_tagManager);
  }
  if (!nodesNeedingFullTags.empty())
  {
    updateNodeTags(collectNodesAndDescendants(nodesNeedingFullTags));
  }

  if (m_preserveNodeIndexDepth == 0u)
  {
    addToNodeIndex(nodes, false);
  }
  if (hasNonBrush)
  {
    invalidateEntityNameCollisions(nodes, false);
    addEntityLinks(nodes, false);
  }
  m_brushVertexIndex->onNodesDidChange(nodes);

  if (hasNonBrush)
  {
    m_selection.invalidate();
    m_selection.invalidateFaceSummary();
    m_cachedSelectionBounds = std::nullopt;
  }
  else if (anyAffectsSelection)
  {
    m_selection.didChangeGeometryNodes(nodes, anySelectedFaceCountChanged);
    m_cachedSelectionBounds = std::nullopt;
  }
}

void Map::brushFacesDidChange(const std::vector<BrushFaceHandle>& brushFaces)
{
  for (const auto& faceHandle : brushFaces)
  {
    faceHandle.node()->invalidateSerializedCache();
  }
  updateFaceTags(brushFaces);
  m_selection.invalidateFaceSummary();
}

void Map::resourcesWereProcessed(const std::vector<gl::ResourceId>& resourceIds)
{
  m_tagManager->invalidateCache();
  updateFaceTagsAfterResourcesWhereProcessed(resourceIds);
  m_selection.invalidateFaceSummary();
}

void Map::selectionWillChange()
{
  if (const auto currentSelectionBounds = selectionBounds())
  {
    m_lastSelectionBounds = currentSelectionBounds;
  }
}

void Map::selectionDidChange(const SelectionChange& selectionChange)
{
  m_repeatStack->clearOnNextPush();
  m_selection.update(selectionChange);
  if (!m_selection.hasNodes())
  {
    m_cachedSelectionBounds = std::nullopt;
  }
  else if (
    m_cachedSelectionBounds && selectionChange.deselectedNodes.empty()
    && !selectionChange.selectedNodes.empty())
  {
    auto merged = *m_cachedSelectionBounds;
    Node::visitAll(
      selectionChange.selectedNodes,
      kdl::overload(
        [](const WorldNode&) {},
        [](const LayerNode&) {},
        [&](const GroupNode& g) { merged = vm::merge(merged, g.logicalBounds()); },
        [&](const EntityNode& e) { merged = vm::merge(merged, e.logicalBounds()); },
        [&](const BrushNode& b) { merged = vm::merge(merged, b.logicalBounds()); },
        [&](const PatchNode& p) { merged = vm::merge(merged, p.logicalBounds()); }));
    m_cachedSelectionBounds = merged;
  }
  else if (
    !selectionChange.deselectedNodes.empty() || !selectionChange.selectedNodes.empty())
  {
    m_cachedSelectionBounds = std::nullopt;
  }
}

void Map::materialCollectionsWillChange()
{
  if (m_suppressMaterialCollectionsReload)
  {
    return;
  }

  m_tagManager->invalidateCache();
  unsetMaterials();
}

void Map::materialCollectionsDidChange()
{
  if (m_suppressMaterialCollectionsReload)
  {
    return;
  }

  clearHotspotDragCache();
  m_tagManager->invalidateCache();
  // a material script added on disk is only found after the refresh
  refreshMaterialFileSystems();

  // Without material scripts, a reload, such as one after a wad change, can't change
  // what the models are shaded with: models never use wads. Reloading them anyway would
  // show the entities as boxes until they have loaded again.
  if (!gameInfo().gameConfig.materialConfig.shaderSearchPath.empty())
  {
    reloadShaders();
    // the models keep the materials of the old shaders until they are loaded again
    clearEntityModels();
    setEntityModels();
  }

  loadMaterials();
  setMaterials();
  updateAllFaceTags();
  m_selection.invalidateFaceSummary();
}

void Map::entityDefinitionsWillChange()
{
  clearEntityDefinitions();
  clearEntityModels();
  clearEntityLinks();
}

void Map::entityDefinitionsDidChange()
{
  loadEntityDefinitions();
  setEntityDefinitions();
  setEntityModels();
  initializeEntityLinks();
}

void Map::modsWillChange()
{
  unsetEntityModels();
  unsetEntityDefinitions();
  clearEntityModels();
}

void Map::modsDidChange()
{
  updateGameSearchPaths();
  setEntityDefinitions();
  setEntityModels();
  updateAllFaceTags();
}

} // namespace tb::mdl

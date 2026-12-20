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

#include "Map_local.h"

#include "base/Logger.h"
#include "base/SimpleParserStatus.h"
#include "fs/DiskIO.h"
#include "fs/PathInfo.h"
#include "gl/MaterialManager.h"
#include "gl/ResourceManager.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EntityDefinitionManager.h"
#include "mdl/EntityDefinitionUtils.h"
#include "mdl/EntityLinkManager.h"
#include "mdl/EntityNaming.h"
#include "mdl/EntityNode.h"
#include "mdl/EnvironmentConfig.h"
#include "mdl/GameFileSystem.h"
#include "mdl/GameInfo.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/LoadEntityDefinitions.h"
#include "mdl/LoadMaterialCollections.h"
#include "mdl/LoadShaders.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Assets.h"
#include "mdl/NodeIndex.h"
#include "mdl/PatchNode.h"
#include "mdl/TagManager.h"
#include "mdl/WadPropertyUtils.h"
#include "mdl/WorldNode.h"
#include "mdl/WorldReader.h"

#include "kd/overload.h"
#include "kd/ranges/to.h"
#include "kd/task_manager.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tb::mdl
{
using namespace map_detail;

namespace map_detail
{
std::filesystem::path findEntityDefinitionFile(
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
} // namespace map_detail

namespace
{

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

} // namespace tb::mdl

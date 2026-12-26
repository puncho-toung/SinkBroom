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
#include "fs/PathInfo.h"
#include "gl/MaterialManager.h"
#include "gl/ResourceManager.h"
#include "mdl/AssetUtils.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/Doom3MaterialParser.h"
#include "mdl/EntityDefinitionManager.h"
#include "mdl/EntityDefinitionUtils.h"
#include "mdl/EntityModelManager.h"
#include "mdl/EntityNode.h"
#include "mdl/EnvironmentConfig.h"
#include "mdl/GameFileSystem.h"
#include "mdl/GameInfo.h"
#include "mdl/GroupNode.h"
#include "mdl/IdTech4MaterialName.h"
#include "mdl/LayerNode.h"
#include "mdl/LoadEntityDefinitions.h"
#include "mdl/LoadMaterialCollections.h"
#include "mdl/LoadShaders.h"
#include "mdl/Map_Assets.h"
#include "mdl/Map_World.h"
#include "mdl/Node.h"
#include "mdl/PatchNode.h"
#include "mdl/TagManager.h"
#include "mdl/WadPropertyUtils.h"
#include "mdl/WorldNode.h"

#include "kd/overload.h"
#include "kd/path_utils.h"
#include "kd/ranges/to.h"
#include "kd/set_temp.h"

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
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tb::mdl
{
using namespace map_detail;

namespace map_detail
{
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
} // namespace map_detail

namespace
{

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

} // namespace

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
  singleMaterialReloadedNotifier(materialName, relMtrPath);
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

} // namespace tb::mdl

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
#include "gl/MaterialManager.h"
#include "gl/ResourceManager.h"
#include "mdl/Brush.h"
#include "mdl/BrushEntityModelValidator.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/BrushVertexIndex.h"
#include "mdl/Command.h"
#include "mdl/CommandProcessor.h"
#include "mdl/DuplicateEntityNameValidator.h"
#include "mdl/EditorContext.h"
#include "mdl/EmptyBrushEntityValidator.h"
#include "mdl/EmptyGroupValidator.h"
#include "mdl/EmptyPropertyKeyValidator.h"
#include "mdl/EmptyPropertyValueValidator.h"
#include "mdl/Entity.h"
#include "mdl/EntityDefinitionManager.h"
#include "mdl/EntityLinkManager.h"
#include "mdl/EntityModelManager.h"
#include "mdl/EntityNaming.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityProperties.h"
#include "mdl/EntityRotationKeyValidator.h"
#include "mdl/EnvironmentConfig.h"
#include "mdl/GameFileSystem.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/InvalidUvScaleValidator.h"
#include "mdl/Issue.h"
#include "mdl/LayerNode.h"
#include "mdl/LinkSourceValidator.h"
#include "mdl/LinkTargetValidator.h"
#include "mdl/LinkedGroupUtils.h"
#include "mdl/LoadMaterialCollections.h"
#include "mdl/LongPropertyKeyValidator.h"
#include "mdl/LongPropertyValueValidator.h"
#include "mdl/MapTextEncoding.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Hotspots.h"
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
#include "mdl/NonIntegerVerticesValidator.h"
#include "mdl/PatchNode.h"
#include "mdl/PointEntityWithBrushesValidator.h"
#include "mdl/PrefabLibrary.h"
#include "mdl/PropertyKeyWithDoubleQuotationMarksValidator.h"
#include "mdl/PropertyValueWithDoubleQuotationMarksValidator.h"
#include "mdl/RepeatStack.h"
#include "mdl/SelectionChange.h"
#include "mdl/SoftMapBoundsValidator.h"
#include "mdl/TagManager.h"
#include "mdl/TransactionScope.h"
#include "mdl/UndoableCommand.h"
#include "mdl/UpdateLinkedGroupsCommand.h"
#include "mdl/WorldBoundsValidator.h"
#include "mdl/WorldNode.h"
#include "mdl/WorldNodePathSeparatorValidator.h"

#include "kd/ranges/to.h"

#include <algorithm>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tb::mdl
{
using namespace map_detail;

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

namespace map_detail
{
std::vector<std::filesystem::path> searchPaths(const WorldNode& worldNode)
{
  return enabledMods(worldNode.entity()) | std::views::transform([](const auto& mod) {
           return std::filesystem::path{mod};
         })
         | kdl::ranges::to<std::vector>();
}

std::unique_ptr<GameFileSystem> createGameFileSystem(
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

std::unique_ptr<EntityNameIndex> makeEntityNameIndex(const WorldNode& worldNode)
{
  const auto& naming = worldNode.entityPropertyConfig().naming;
  return naming ? std::make_unique<EntityNameIndex>(naming->nameKey) : nullptr;
}
} // namespace map_detail

namespace
{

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

} // namespace

const std::string Map::DefaultDocumentName("unnamed.map");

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

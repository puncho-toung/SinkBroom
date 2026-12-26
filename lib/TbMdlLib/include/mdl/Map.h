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

#include "base/Logger.h"
#include "base/Notifier.h"
#include "base/NotifierConnection.h"
#include "base/Result.h"
#include "gl/ResourceId.h"
#include "gl/TextureResource.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/ExportOptions.h"
#include "mdl/HotspotSheet.h"
#include "mdl/NodeHandleManager.h"
#include "mdl/NodeIndex.h"
#include "mdl/Selection.h"

#include "vm/bbox.h"
#include "vm/mat.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kdl
{
class task_manager;
} // namespace kdl

namespace tb
{
class Logger;

namespace gl
{
class MaterialManager;
class ResourceManager;

struct ProcessContext;
} // namespace gl

namespace mdl
{
enum class MapFormat;
enum class MapTextEncoding;
enum class PasteType;
enum class TransactionScope;
enum class WrapStyle;

class BrushNode;
class BrushVertexIndex;
class Command;
class CommandProcessor;
class EditorContext;
class EntityDefinitionManager;
class EntityLinkManager;
class EntityModelManager;
class EntityNameIndex;
class GameFileSystem;
class Grid;
class GroupNode;
class IndexedShaders;
class Issue;
class LayerNode;
class Node;
class NodeIndex;
class HotspotLibrary;
class PickResult;
class PointTrace;
class PrefabLibrary;
class RepeatStack;
class SerializedMapSnapshot;
class SmartTag;
class TagManager;
class UndoableCommand;
class WorldNode;

enum class VisualEffect;

enum class ArmedPaintSource
{
  Material,
  HotspotSheet,
};

struct EnvironmentConfig;
struct GameInfo;
struct HotspotFittedFaceRecord;
struct MapReadProgress;
struct SelectionChange;
struct SoftMapBounds;

struct PreparedMapLoad
{
  const EnvironmentConfig* environmentConfig = nullptr;
  const GameInfo* gameInfo = nullptr;
  std::filesystem::path gamePath;
  vm::bbox3d worldBounds;
  std::filesystem::path path;
  std::unique_ptr<GameFileSystem> gameFileSystem;
  std::shared_ptr<const IndexedShaders> shaders;
  std::unique_ptr<EntityDefinitionManager> entityDefinitionManager;
  std::unique_ptr<gl::MaterialManager> materialManager;
  std::unique_ptr<TagManager> tagManager;
  // Must be destroyed before entityDefinitionManager and materialManager so
  // ~WorldNode's AssetReference decrements point at live managers.
  std::unique_ptr<WorldNode> worldNode;
  std::unique_ptr<NodeIndex> nodeIndex;
  std::unique_ptr<EntityLinkManager> entityLinkManager;
  std::unique_ptr<EntityNameIndex> entityNameIndex;
  std::vector<std::shared_ptr<gl::TextureResource>> pendingTextureResources;
  std::vector<std::pair<LogLevel, std::string>> logMessages;

  PreparedMapLoad();
  ~PreparedMapLoad();
  PreparedMapLoad(PreparedMapLoad&&) noexcept;
  PreparedMapLoad& operator=(PreparedMapLoad&&) noexcept;
};

class Map
{
public:
  static const std::string DefaultDocumentName;

private:
  const EnvironmentConfig& m_environmentConfig;
  const GameInfo& m_gameInfo;
  std::filesystem::path m_gamePath;
  std::unique_ptr<GameFileSystem> m_gameFileSystem;

  kdl::task_manager& m_taskManager;
  gl::ResourceManager& m_resourceManager;
  Logger& m_logger;

  std::unique_ptr<EntityDefinitionManager> m_entityDefinitionManager;
  std::unique_ptr<EntityModelManager> m_entityModelManager;
  std::unique_ptr<gl::MaterialManager> m_materialManager;
  std::unique_ptr<TagManager> m_tagManager;

  std::unique_ptr<EditorContext> m_editorContext;
  std::unique_ptr<Grid> m_grid;

  std::unique_ptr<WorldNode> m_worldNode;
  vm::bbox3d m_worldBounds;

  std::unique_ptr<NodeIndex> m_nodeIndex;
  std::unique_ptr<BrushVertexIndex> m_brushVertexIndex;
  std::unique_ptr<EntityLinkManager> m_entityLinkManager;
  // only for games with entity naming rules
  std::unique_ptr<EntityNameIndex> m_entityNameIndex;

  size_t m_preserveNodeIndexDepth = 0u;
  bool m_lastNodesChangeAffectedVisibilityFilters = true;
  bool m_rebuildBrushVertexIndexOnTransactionEnd = false;
  bool m_suppressMaterialCollectionsReload = false;

  NodeHandleManager m_nodeHandles;

  std::string m_currentMaterialName;
  ArmedPaintSource m_armedPaintSource = ArmedPaintSource::Material;

  /*
   * All actions pushed to this stack can be repeated later. The stack must be
   * primed to be cleared whenever the selection changes. The effect is that
   * changing the selection automatically begins a new "macro", but at the same
   * time the current repeat stack can still be repeated after the selection
   * was changed.
   */
  std::unique_ptr<RepeatStack> m_repeatStack;

  std::unique_ptr<CommandProcessor> m_commandProcessor;

  std::filesystem::path m_path = DefaultDocumentName;
  size_t m_lastSaveModificationCount = 0;
  size_t m_modificationCount = 0;

  Selection m_selection;
  mutable std::optional<vm::bbox3d> m_cachedSelectionBounds;
  std::optional<vm::bbox3d> m_lastSelectionBounds;

  // Picture-only drag (ES S3): while a transform drag of a large selection is active,
  // the selection is drawn and measured through this preview transform and the real
  // geometry is left untouched; one real transform runs on commit.
  std::optional<vm::mat4x4d> m_dragPreviewTransform;
  vm::bbox3d m_dragPreviewStartBounds;
  mutable std::optional<vm::bbox3d> m_dragPreviewBounds;

public: // notification
  Notifier<> mapWasSavedNotifier;
  Notifier<const std::filesystem::path&, const Error&> mapSaveFailedNotifier;

  Notifier<> modificationStateDidChangeNotifier;

  Notifier<> editorContextDidChangeNotifier;
  Notifier<> currentLayerDidChangeNotifier;
  Notifier<> currentMaterialNameDidChangeNotifier;

  Notifier<> selectionWillChangeNotifier;
  Notifier<const SelectionChange&> selectionDidChangeNotifier;
  Notifier<> dragPreviewDidChangeNotifier;

  Notifier<const std::vector<Node*>&> nodesWereAddedNotifier;
  Notifier<const std::vector<Node*>&> nodesWillBeRemovedNotifier;
  Notifier<const std::vector<Node*>&> nodesWereRemovedNotifier;
  Notifier<const std::vector<Node*>&> nodesWillChangeNotifier;
  Notifier<const std::vector<Node*>&> nodesDidChangeNotifier;

  Notifier<const std::vector<Node*>&> nodeVisibilityDidChangeNotifier;
  Notifier<const std::vector<Node*>&> nodeLockingDidChangeNotifier;

  Notifier<> groupWasOpenedNotifier;
  Notifier<> groupWasClosedNotifier;

  Notifier<> materialCollectionsWillChangeNotifier;
  Notifier<> materialCollectionsDidChangeNotifier;
  Notifier<const std::string&, const std::filesystem::path&> singleMaterialReloadedNotifier;

  Notifier<> materialUsageCountsDidChangeNotifier;

  Notifier<> entityDefinitionsWillChangeNotifier;
  Notifier<> entityDefinitionsDidChangeNotifier;

  Notifier<> modsWillChangeNotifier;
  Notifier<> modsDidChangeNotifier;

  Notifier<VisualEffect> triggerVisualEffectNotifier;
  Notifier<> hotspotSessionDidChangeNotifier;

private:
  NotifierConnection m_notifierConnection;

  // Declared after the notifiers so that it can observe them, and constructed before
  // connectObservers() runs, so that its observers run before the map's own: it must
  // release its entity definitions before the map deletes them. Those that must run
  // after the map's, to assign reloaded definitions, it connects when the constructor
  // calls PrefabLibrary::connectObserversAfterMap.
  std::unique_ptr<PrefabLibrary> m_prefabLibrary;
  std::unique_ptr<HotspotLibrary> m_hotspotLibrary;
  HotspotSessionState m_hotspotSessionState;
  uint64_t m_hotspotMapSeed = 0;
  std::vector<TransactionScope> m_transactionScopeStack;

  struct AsyncSaveState;
  mutable std::unique_ptr<AsyncSaveState> m_asyncSave;
  struct HotspotDragCache;
  std::unique_ptr<HotspotDragCache> m_hotspotDragCache;

  struct PlaceholderTag
  {
  };
  struct PreparedTag
  {
  };

  Map(
    PlaceholderTag,
    const EnvironmentConfig& environmentConfig,
    const GameInfo& gameInfo,
    std::filesystem::path gamePath,
    std::unique_ptr<WorldNode> worldNode,
    const vm::bbox3d& worldBounds,
    kdl::task_manager& taskManager,
    gl::ResourceManager& resourceManager,
    Logger& logger);

  Map(
    PreparedTag,
    PreparedMapLoad prepared,
    kdl::task_manager& taskManager,
    gl::ResourceManager& resourceManager,
    Logger& logger);

public: // misc
  Map(
    const EnvironmentConfig& environmentConfig,
    const GameInfo& gameInfo,
    std::filesystem::path gamePath,
    std::unique_ptr<WorldNode> worldNode,
    const vm::bbox3d& worldBounds,
    kdl::task_manager& taskManager,
    gl::ResourceManager& resourceManager,
    Logger& logger);

  Map(
    const EnvironmentConfig& environmentConfig,
    const GameInfo& gameInfo,
    std::filesystem::path gamePath,
    std::unique_ptr<WorldNode> worldNode,
    const vm::bbox3d& worldBounds,
    std::filesystem::path path,
    kdl::task_manager& taskManager,
    gl::ResourceManager& resourceManager,
    Logger& logger);

  ~Map();

  static Result<std::unique_ptr<Map>> createMap(
    const EnvironmentConfig& environmentConfig,
    const GameInfo& gameInfo,
    std::filesystem::path gamePath,
    MapFormat mapFormat,
    const vm::bbox3d& worldBounds,
    kdl::task_manager& taskManager,
    gl::ResourceManager& resourceManager,
    Logger& logger);

  static Result<std::unique_ptr<Map>> loadMap(
    const EnvironmentConfig& environmentConfig,
    const GameInfo& gameInfo,
    std::filesystem::path gamePath,
    MapFormat mapFormat,
    const vm::bbox3d& worldBounds,
    std::filesystem::path path,
    kdl::task_manager& taskManager,
    gl::ResourceManager& resourceManager,
    Logger& logger);

  static std::unique_ptr<Map> createPlaceholder(
    const EnvironmentConfig& environmentConfig,
    const GameInfo& gameInfo,
    std::filesystem::path gamePath,
    MapFormat mapFormat,
    const vm::bbox3d& worldBounds,
    kdl::task_manager& taskManager,
    gl::ResourceManager& resourceManager,
    Logger& logger);

  static Result<PreparedMapLoad> prepareLoadMap(
    const EnvironmentConfig& environmentConfig,
    const GameInfo& gameInfo,
    std::filesystem::path gamePath,
    MapFormat mapFormat,
    const vm::bbox3d& worldBounds,
    std::filesystem::path path,
    kdl::task_manager& taskManager,
    const MapReadProgress& progress);

  static Result<PreparedMapLoad> prepareLoadMap(
    const EnvironmentConfig& environmentConfig,
    const GameInfo& gameInfo,
    std::filesystem::path gamePath,
    MapFormat mapFormat,
    const vm::bbox3d& worldBounds,
    std::filesystem::path path,
    kdl::task_manager& taskManager);

  static std::unique_ptr<Map> finishLoadMap(
    PreparedMapLoad prepared,
    kdl::task_manager& taskManager,
    gl::ResourceManager& resourceManager,
    Logger& logger);

  Logger& logger();

  kdl::task_manager& taskManager();

  gl::ResourceManager& resourceManager();
  const gl::ResourceManager& resourceManager() const;

  EntityDefinitionManager& entityDefinitionManager();
  const EntityDefinitionManager& entityDefinitionManager() const;

  EntityModelManager& entityModelManager();
  const EntityModelManager& entityModelManager() const;

  PrefabLibrary& prefabLibrary();
  const PrefabLibrary& prefabLibrary() const;

  HotspotLibrary& hotspotLibrary();
  const HotspotLibrary& hotspotLibrary() const;

  HotspotSessionState& hotspotSessionState();
  const HotspotSessionState& hotspotSessionState() const;

  uint64_t hotspotMapSeed() const;
  bool isHotspotIslandEnabled(const std::string& sheetKey, uint32_t islandId) const;
  void setHotspotIslandEnabled(const std::string& sheetKey, uint32_t islandId, bool enabled);
  bool toggleHotspotIslandEnabled(const std::string& sheetKey, uint32_t islandId);
  bool isHotspotIslandRandomRotation(
    const std::string& sheetKey, uint32_t islandId) const;
  void setHotspotIslandRandomRotation(
    const std::string& sheetKey, uint32_t islandId, bool enabled);
  bool toggleHotspotIslandRandomRotation(const std::string& sheetKey, uint32_t islandId);
  void resetHotspotSheetRegions(const std::string& sheetKey);
  const std::string& selectedHotspotSheetKey() const;
  void setSelectedHotspotSheetKey(std::string sheetKey);

  // Thread-safe drag-scoped cache of pre-drag hotspot fits per BrushNode
  // (populated on drag tick 1 and cleared when the long-running drag ends).
  bool lookupHotspotDragFits(
    const BrushNode* brushNode,
    uint64_t geometryId,
    std::vector<std::optional<HotspotFittedFaceRecord>>& outRecords) const;
  void storeHotspotDragFits(
    const BrushNode* brushNode,
    uint64_t geometryId,
    std::vector<std::optional<HotspotFittedFaceRecord>> records);
  void markHotspotDragBrushEdited(BrushNode* brushNode);
  void clearHotspotDragCache();

  gl::MaterialManager& materialManager();
  const gl::MaterialManager& materialManager() const;

  bool tryReloadSingleMaterial(
    const std::filesystem::path& mtrPath,
    const std::string& declPath,
    const std::optional<std::filesystem::path>& movedFromMtrPath = std::nullopt);

  TagManager& tagManager();
  const TagManager& tagManager() const;

  EditorContext& editorContext();
  const EditorContext& editorContext() const;

  Grid& grid();
  const Grid& grid() const;

  const EnvironmentConfig& environmentConfig() const;

  const GameInfo& gameInfo() const;

  const vm::bbox3d& worldBounds() const;

  const WorldNode& worldNode() const;
  WorldNode& worldNode();

  MapTextEncoding encoding() const;

  NodeHandleManager& nodeHandles();
  const NodeHandleManager& nodeHandles() const;

  const std::string& currentMaterialName() const;
  void setCurrentMaterialName(const std::string& currentMaterialName);

  ArmedPaintSource armedPaintSource() const;
  void setArmedPaintSource(ArmedPaintSource armedPaintSource);

  CommandProcessor& commandProcessor();
  const CommandProcessor& commandProcessor() const;

  template <typename NodeType = Node>
  std::vector<NodeType*> findNodes(std::string_view pattern) const
  {
    return m_nodeIndex ? m_nodeIndex->findNodes<NodeType>(pattern)
                       : std::vector<NodeType*>{};
  }

  /**
   * Lazy-built incremental spatial index from lattice positions to BrushNodes (ES Piece V).
   */
  BrushVertexIndex& brushVertexIndex();
  const BrushVertexIndex& brushVertexIndex() const;

  class ScopedPreserveNodeIndex
  {
  private:
    Map& m_map;
    bool m_active = false;

  public:
    explicit ScopedPreserveNodeIndex(Map& map, bool active = true);
    ~ScopedPreserveNodeIndex();

    deleteCopyAndMove(ScopedPreserveNodeIndex);
  };

  bool lastNodesChangeAffectedVisibilityFilters() const;

  const EntityLinkManager& entityLinkManager() const;
  /**
   * Returns the entities of this map by name, or null if the game has no entity naming
   * rules.
   */
  const EntityNameIndex* entityNameIndex() const;

public: // game path
  // This is updated whenever the game path is changed via the preferences
  const std::filesystem::path& gamePath() const;
  void setGamePath(std::filesystem::path gamePath);
  const GameFileSystem& gameFileSystem() const;

public: // persistence
  using SaveWriterFn = std::function<Result<void>(
    const std::filesystem::path&, const SerializedMapSnapshot&)>;

  Result<std::unique_ptr<Map>> reload();

  SerializedMapSnapshot gatherSerializedMap() const;

  Result<void> save();
  Result<void> saveAs(const std::filesystem::path& path);
  Result<void> saveTo(const std::filesystem::path& path) const;
  Result<void> exportAs(const ExportOptions& options) const;

  Result<void> saveAsync();
  Result<void> saveAsAsync(const std::filesystem::path& path);
  Result<void> saveToAsync(const std::filesystem::path& path, bool isAutosave = false);
  Result<void> autosaveToAsync(const std::filesystem::path& mapPath, size_t maxBackups);

  bool hasPendingSave() const;
  void processCompletedSaves();
  Result<void> waitForPendingSaves();
  void waitForPendingSavesOnly() const;

private:
  Result<void> drainCompletedSaves();

public:
  void setOnSaveCompletedCallback(std::function<void()> callback);
  void setSaveWriterForTesting(SaveWriterFn writer);

  bool persistent() const;
  std::string filename() const;
  const std::filesystem::path& path() const;

  bool modified() const;
  size_t modificationCount() const;

  void incModificationCount(size_t delta = 1);
  void decModificationCount(size_t delta = 1);

private:
  void setPath(const std::filesystem::path& path);
  void setLastSaveModificationCount();
  void clearModificationCount();

public: // selection management
  const Selection& selection() const;

  const vm::bbox3d referenceBounds() const;
  const std::optional<vm::bbox3d>& lastSelectionBounds() const;
  const std::optional<vm::bbox3d>& selectionBounds() const;

  /**
   * Picture-only drag (ES S3). While active, selectionBounds() and the selection
   * renderer follow `transform` applied to the drag-start bounds/geometry; the model is
   * unchanged until the tool runs the one real transform on commit. beginDragPreview()
   * captures the current selection bounds; the tool updates the transform each step and
   * ends the preview before committing (or on cancel).
   */
  void beginDragPreview();
  void updateDragPreview(const vm::mat4x4d& transform);
  void endDragPreview();
  const std::optional<vm::mat4x4d>& dragPreviewTransform() const;

public: // tag management
  void registerSmartTags();

private:
  void initializeAllNodeTags();
  void initializeNodeTags(const std::vector<Node*>& nodes);
  void clearNodeTags(const std::vector<Node*>& nodes);
  void updateNodeTags(const std::vector<Node*>& nodes);

  void updateFaceTags(const std::vector<BrushFaceHandle>& faces);
  void updateAllFaceTags();

  void updateFaceTagsAfterResourcesWhereProcessed(
    const std::vector<gl::ResourceId>& resourceIds);

private: // validation
  void registerValidators();
  void invalidateEntityNameCollisions(const std::vector<Node*>& nodes, bool recurse);

public:
  void setIssueHidden(const Issue& issue, bool hidden);

private: // Asset management
  void loadAssets();
  void clearAssets();

  void loadEntityDefinitions();
  void clearEntityDefinitions();

  void reloadShaders();

  void reloadMaterials();
  void refreshMaterialFileSystems();
  void loadMaterials();
  void clearMaterials();

  void setMaterials();
  void setMaterials(const std::vector<Node*>& nodes);
  void setMaterials(const std::vector<BrushFaceHandle>& faceHandles);
  void unsetMaterials();
  void unsetMaterials(const std::vector<Node*>& nodes);

  void setEntityDefinitions();
  void setEntityDefinitions(const std::vector<Node*>& nodes);
  void unsetEntityDefinitions();
  void unsetEntityDefinitions(const std::vector<Node*>& nodes);

  void clearEntityModels();

  void setEntityModels();
  void setEntityModels(const std::vector<Node*>& nodes);
  void unsetEntityModels();
  void unsetEntityModels(const std::vector<Node*>& nodes);

  void updateGameSearchPaths();

private:
  void updateGameFileSystem();

private: // index management
  void initializeNodeIndex();
  void addToNodeIndex(const std::vector<Node*>& nodes, bool recurse);
  void removeFromNodeIndex(const std::vector<Node*>& nodes, bool recurse);

private: // entity link management
  void initializeEntityLinks();
  void clearEntityLinks();
  void addEntityLinks(const std::vector<Node*>& nodes, bool recurse);
  void removeEntityLinks(const std::vector<Node*>& nodes, bool recurse);

public: // command processing
  bool canUndoCommand() const;
  bool canRedoCommand() const;
  const std::string* undoCommandName() const;
  const std::string* redoCommandName() const;
  void undoCommand();
  void discardLastUndoCommand();
  void redoCommand();

  bool isCommandCollationEnabled() const;
  void setIsCommandCollationEnabled(bool isCommandCollationEnabled);

  using RepeatableCommand = std::function<void()>;
  void pushRepeatableCommand(RepeatableCommand command);
  bool canRepeatCommands() const;
  void repeatCommands();
  void clearRepeatableCommands();

  void startTransaction(std::string name, TransactionScope scope);
  void rollbackTransaction();
  bool commitTransaction();
  void cancelTransaction();
  // a transaction is open, so that a commit now would not be the outermost one
  bool isTransactionActive() const;

  bool isCurrentDocumentStateObservable() const;

  bool throwExceptionDuringCommand();

  bool execute(std::unique_ptr<Command>&& command);
  bool executeAndStore(std::unique_ptr<UndoableCommand>&& command);

private: // observers
  void connectObservers();
  void nodesWereAdded(const std::vector<Node*>& nodes);
  void nodesWillBeRemoved(const std::vector<Node*>& nodes);
  void nodesWereRemoved(const std::vector<Node*>& nodes);
  void nodesWillChange(const std::vector<Node*>& nodes);
  void nodesDidChange(const std::vector<Node*>& nodes);
  void brushFacesDidChange(const std::vector<BrushFaceHandle>& brushFaces);
  void resourcesWereProcessed(const std::vector<gl::ResourceId>&);
  void selectionWillChange();
  void selectionDidChange(const SelectionChange& selectionChange);
  void materialCollectionsWillChange();
  void materialCollectionsDidChange();
  void entityDefinitionsWillChange();
  void entityDefinitionsDidChange();
  void modsWillChange();
  void modsDidChange();
};

} // namespace mdl
} // namespace tb

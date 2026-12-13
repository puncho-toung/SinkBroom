/*
 Copyright (C) 2010 Kristian Duske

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

#include "ui/MapDocument.h"

#include "base/LoggingHub.h"
#include "base/PreferenceManager.h"
#include "fs/DiskIO.h"
#include "gl/MaterialManager.h"
#include "gl/ResourceManager.h"
#include "mdl/Autosaver.h"
#include "mdl/CommandProcessor.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityModelManager.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/Grid.h"
#include "mdl/LinkedGroupUtils.h"
#include "mdl/LoadMaterialCollections.h"
#include "mdl/Map.h"
#include "mdl/NodeReader.h"
#include "mdl/NodeWriter.h"
#include "mdl/PortalFile.h"
#include "mdl/PrefabLibrary.h"
#include "mdl/PushSelection.h"
#include "mdl/Transaction.h"
#include "mdl/UpdateLinkedGroupsHelper.h"
#include "mdl/WorldReader.h"
#include "prefs/Preferences.h"
#include "render/AasOverlayRenderer.h"
#include "render/MapRenderer.h"

#include "kd/contracts.h"
#include "kd/result.h"
#include "kd/task_manager.h"

#include "vm/polygon.h"
#include "vm/scalar.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <type_traits>
#include <vector>


namespace tb::ui
{
namespace
{

// Soft map bounds come from a game config. Until now they were only drawn, so a malformed
// one did no harm, but one with a non-finite coordinate or a min above its max must not
// become the hard world bound.
bool isUsableAsWorldBounds(const vm::bbox3d& bounds)
{
  for (size_t i = 0; i < 3; ++i)
  {
    if (
      !vm::is_finite(bounds.min[i]) || !vm::is_finite(bounds.max[i])
      || bounds.min[i] > bounds.max[i])
    {
      return false;
    }
  }
  return true;
}

} // namespace

const vm::bbox3d MapDocument::DefaultWorldBounds(-32768.0, 32768.0);

vm::bbox3d MapDocument::worldBoundsForGame(const mdl::GameConfig& gameConfig)
{
  return gameConfig.softMapBounds && isUsableAsWorldBounds(*gameConfig.softMapBounds)
           ? vm::merge(DefaultWorldBounds, *gameConfig.softMapBounds)
           : DefaultWorldBounds;
}

MapDocument::MapDocument(
  kdl::task_manager& taskManager, gl::ResourceManager& resourceManager)
  : m_taskManager{&taskManager}
  , m_resourceManager{&resourceManager}
  , m_loggingHub{std::make_unique<LoggingHub>()}
{
  connectObservers();
}

MapDocument::MapDocument(MapDocument&&) noexcept = default;
MapDocument& MapDocument::operator=(MapDocument&&) noexcept = default;

Result<std::unique_ptr<MapDocument>> MapDocument::createDocument(
  const mdl::EnvironmentConfig& environmentConfig,
  const mdl::GameInfo& gameInfo,
  mdl::MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  kdl::task_manager& taskManager,
  gl::ResourceManager& resourceManager)
{
  auto document = std::make_unique<MapDocument>(taskManager, resourceManager);
  return document->create(environmentConfig, gameInfo, mapFormat, worldBounds)
         | kdl::transform([&]() { return std::move(document); });
}

Result<std::unique_ptr<MapDocument>> MapDocument::loadDocument(
  const mdl::EnvironmentConfig& environmentConfig,
  const mdl::GameInfo& gameInfo,
  mdl::MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  std::filesystem::path path,
  kdl::task_manager& taskManager,
  gl::ResourceManager& resourceManager)
{
  auto document = std::make_unique<MapDocument>(taskManager, resourceManager);
  return document->load(
           environmentConfig, gameInfo, mapFormat, worldBounds, std::move(path))
         | kdl::transform([&]() { return std::move(document); });
}

std::unique_ptr<MapDocument> MapDocument::createPlaceholder(
  const mdl::EnvironmentConfig& environmentConfig,
  const mdl::GameInfo& gameInfo,
  const mdl::MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  kdl::task_manager& taskManager,
  gl::ResourceManager& resourceManager)
{
  auto document = std::make_unique<MapDocument>(taskManager, resourceManager);
  auto map = mdl::Map::createPlaceholder(
    environmentConfig,
    gameInfo,
    pref(gameInfo.gamePathPreference),
    mapFormat,
    worldBounds,
    taskManager,
    resourceManager,
    document->logger());
  document->setMap(std::move(map));
  return document;
}

void MapDocument::installLoadedMap(std::unique_ptr<mdl::Map> map)
{
  setMap(std::move(map));
  documentWasLoadedNotifier();
}

MapDocument::~MapDocument()
{
  if (isPointFileLoaded())
  {
    unloadPointFile();
  }
  if (isPortalFileLoaded())
  {
    unloadPortalFile();
  }
}

Result<void> MapDocument::create(
  const mdl::EnvironmentConfig& environmentConfig,
  const mdl::GameInfo& gameInfo,
  mdl::MapFormat mapFormat,
  const vm::bbox3d& worldBounds)
{
  return mdl::Map::createMap(
           environmentConfig,
           gameInfo,
           pref(gameInfo.gamePathPreference),
           mapFormat,
           worldBounds,
           *m_taskManager,
           *m_resourceManager,
           logger())
         | kdl::transform([&](auto map) {
             setMap(std::move(map));
             documentWasLoadedNotifier();
           });
}

Result<void> MapDocument::load(
  const mdl::EnvironmentConfig& environmentConfig,
  const mdl::GameInfo& gameInfo,
  mdl::MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  std::filesystem::path path)
{
  return mdl::Map::loadMap(
           environmentConfig,
           gameInfo,
           pref(gameInfo.gamePathPreference),
           mapFormat,
           worldBounds,
           std::move(path),
           *m_taskManager,
           *m_resourceManager,
           logger())
         | kdl::transform([&](auto map) {
             setMap(std::move(map));
             documentWasLoadedNotifier();
           });
}

Result<void> MapDocument::reload()
{
  return m_map->reload() | kdl::transform([&](auto map) {
           setMap(std::move(map));
           documentWasLoadedNotifier();
         });
}

void MapDocument::triggerAutosave()
{
  m_autosaver->triggerAutosaveAsync();
}

void MapDocument::setMap(std::unique_ptr<mdl::Map> map)
{
  if (m_map)
  {
    (void)m_map->waitForPendingSaves();
  }
  m_mapNotifierConnection.disconnect();
  m_autosaver.reset();
  m_mapRenderer.reset();
  m_map = std::move(map);
  m_mapRenderer = std::make_unique<render::MapRenderer>(*m_map);
  m_autosaver = std::make_unique<mdl::Autosaver>(
    *m_map,
    std::chrono::milliseconds(10 * 60 * 1000),
    static_cast<size_t>(std::max(1, pref(Preferences::AutosaveMaxBackups))));

  updateMapFromPreferences();
  connectMapObservers();
}

void MapDocument::updateMapFromPreferences()
{
  m_map->setGamePath(pref(m_map->gameInfo().gamePathPreference));
  // the library reads no preferences; the prefab panel rescans it when this changes
  m_map->prefabLibrary().setUserRoot(pref(m_map->gameInfo().prefabPathPreference));
  const auto newHotspotRoot =
    mdl::HotspotLibrary::normalizeUserRoot(pref(m_map->gameInfo().hotspotPathPreference));
  const bool hotspotRootChanged = m_map->hotspotLibrary().userRoot() != newHotspotRoot;
  m_map->hotspotLibrary().setUserRoot(newHotspotRoot);
  if (
    hotspotRootChanged
    || (!m_map->hotspotLibrary().scannedOnce() && !m_map->hotspotLibrary().scanning()))
  {
    m_map->hotspotLibrary().rescan();
  }

  if (m_autosaver)
  {
    m_autosaver->setMaxBackups(
      static_cast<size_t>(std::max(1, pref(Preferences::AutosaveMaxBackups))));
  }

  m_map->editorContext().setShowPointEntities(pref(Preferences::ShowPointEntities));
  m_map->editorContext().setShowBrushes(pref(Preferences::ShowBrushes));
  m_map->editorContext().setShowPatches(pref(Preferences::ShowPatches));
  m_map->editorContext().setAlignmentLock(pref(Preferences::AlignmentLock));
  m_map->editorContext().setUvLock(pref(Preferences::UvLock));
  m_map->editorContext().setHotspotKeepFitted(pref(Preferences::HotspotKeepFitted));
}

mdl::Map& MapDocument::map()
{
  return *m_map;
}

const mdl::Map& MapDocument::map() const
{
  return *m_map;
}

render::MapRenderer& MapDocument::mapRenderer()
{
  return *m_mapRenderer;
}

const render::MapRenderer& MapDocument::mapRenderer() const
{
  return *m_mapRenderer;
}

Logger& MapDocument::logger()
{
  return *m_loggingHub;
}

void MapDocument::setTargetLogger(Logger* targetLogger)
{
  m_loggingHub->setTargetLogger(targetLogger);
}

mdl::PointTrace* MapDocument::pointTrace()
{
  return m_pointFile ? &m_pointFile->trace : nullptr;
}

const std::vector<vm::polygon3f>* MapDocument::portals() const
{
  return m_portalFile ? &m_portalFile->portals : nullptr;
}

void MapDocument::loadPointFile(std::filesystem::path path)
{
  static_assert(
    !std::is_reference_v<decltype(path)>,
    "path must be passed by value because reloadPointFile() passes m_pointFilePath");

  if (isPointFileLoaded())
  {
    unloadPointFile();
  }

  fs::Disk::withInputStream(path, [&](auto& stream) {
    return mdl::loadPointFile(stream) | kdl::transform([&](auto trace) {
             logger().info() << "Loaded point file " << path;
             m_pointFile = PointFile{std::move(trace), std::move(path)};
             pointFileWasLoadedNotifier();
           });
  }) | kdl::transform_error([&](auto e) {
    logger().error() << "Couldn't load portal file " << path << ": " << e.msg;
    m_pointFile = {};
  });
}

bool MapDocument::isPointFileLoaded() const
{
  return m_pointFile != std::nullopt;
}

bool MapDocument::canReloadPointFile() const
{
  return isPointFileLoaded();
}

void MapDocument::reloadPointFile()
{
  contract_pre(isPointFileLoaded());

  loadPointFile(m_pointFile->path);
}

void MapDocument::unloadPointFile()
{
  contract_pre(isPointFileLoaded());

  m_pointFile = std::nullopt;

  logger().info() << "Unloaded point file";
  pointFileWasUnloadedNotifier();
}

void MapDocument::loadPortalFile(std::filesystem::path path)
{
  static_assert(
    !std::is_reference_v<decltype(path)>,
    "path must be passed by value because reloadPortalFile() passes m_portalFilePath");

  if (!mdl::canLoadPortalFile(path))
  {
    return;
  }

  if (isPortalFileLoaded())
  {
    unloadPortalFile();
  }

  fs::Disk::withInputStream(path, [&](auto& stream) {
    return mdl::loadPortalFile(stream) | kdl::transform([&](auto portalFile) {
             logger().info() << "Loaded portal file " << path;
             m_portalFile = {std::move(portalFile), std::move(path)};
             portalFileWasLoadedNotifier();
           });
  }) | kdl::transform_error([&](auto e) {
    logger().error() << "Couldn't load portal file " << path << ": " << e.msg;
    m_portalFile = std::nullopt;
  });
}

bool MapDocument::isPortalFileLoaded() const
{
  return m_portalFile != std::nullopt;
}

bool MapDocument::canReloadPortalFile() const
{
  return m_portalFile && mdl::canLoadPortalFile(m_portalFile->path);
}

void MapDocument::reloadPortalFile()
{
  contract_pre(isPortalFileLoaded());

  loadPortalFile(m_portalFile->path);
}

void MapDocument::unloadPortalFile()
{
  contract_pre(isPortalFileLoaded());

  m_portalFile = std::nullopt;

  logger().info() << "Unloaded portal file";
  portalFileWasUnloadedNotifier();
}

render::AasOverlayRenderer* MapDocument::aasOverlayRenderer()
{
  return m_aasOverlayRenderer.get();
}

const render::AasOverlayRenderer* MapDocument::aasOverlayRenderer() const
{
  return m_aasOverlayRenderer.get();
}

void MapDocument::setAasOverlayRenderer(
  std::unique_ptr<render::AasOverlayRenderer> renderer)
{
  m_aasOverlayRenderer = std::move(renderer);
  // Phase 2C H3: nothing to pick without an overlay
  if (!m_aasOverlayRenderer)
  {
    setAasEdgePickMode(false);
    setAasAreaPickMode(false); // Phase 2C H4
  }
  aasOverlayDidChangeNotifier();
}

void MapDocument::requestAasOverlayPlace(const vm::vec3f& place, const float distance)
{
  aasOverlayPlaceRequestNotifier(place, distance);
}

bool MapDocument::aasEdgePickMode() const
{
  return m_aasEdgePickMode;
}

void MapDocument::setAasEdgePickMode(const bool on)
{
  const auto mode = on && m_aasOverlayRenderer != nullptr;
  if (mode)
  {
    // Phase 2C H4: one pick mode at a time; the area mode ends first
    setAasAreaPickMode(false);
  }
  if (mode != m_aasEdgePickMode)
  {
    m_aasEdgePickMode = mode;
    aasEdgePickModeDidChangeNotifier(mode);
  }
}

void MapDocument::aasEdgeWasPicked(const mdl::AasEdgePick* pick)
{
  aasEdgeWasPickedNotifier(pick);
}

bool MapDocument::aasAreaPickMode() const
{
  return m_aasAreaPickMode;
}

void MapDocument::setAasAreaPickMode(const bool on)
{
  // Phase 2C H4: on only with an overlay; the edge pick mode ends first
  const auto mode = on && m_aasOverlayRenderer != nullptr;
  if (mode)
  {
    setAasEdgePickMode(false);
  }
  if (mode != m_aasAreaPickMode)
  {
    m_aasAreaPickMode = mode;
    aasAreaPickModeDidChangeNotifier(mode);
  }
}

void MapDocument::aasAreasWerePicked(const AasPickedAreas& pick)
{
  aasAreasWerePickedNotifier(pick);
}

void MapDocument::connectObservers()
{
  m_notifierConnection += m_resourceManager->resourcesWereProcessedNotifier.connect(
    resourcesWereProcessedNotifier);

  m_notifierConnection +=
    documentWasLoadedNotifier.connect(this, &MapDocument::documentWasLoaded);

  m_notifierConnection +=
    transactionDoneNotifier.connect(this, &MapDocument::transactionDone);
  m_notifierConnection +=
    transactionUndoneNotifier.connect(this, &MapDocument::transactionUndone);

  auto& prefs = PreferenceManager::instance();
  m_notifierConnection +=
    prefs.preferenceDidChangeNotifier.connect(this, &MapDocument::preferenceDidChange);
}

void MapDocument::connectMapObservers()
{
  contract_assert(m_map != nullptr);

  m_mapNotifierConnection.disconnect();
  m_mapNotifierConnection += m_map->mapWasSavedNotifier.connect(documentWasSavedNotifier);
  m_mapNotifierConnection +=
    m_map->mapSaveFailedNotifier.connect(documentSaveFailedNotifier);
  m_mapNotifierConnection += m_map->modificationStateDidChangeNotifier.connect(
    modificationStateDidChangeNotifier);
  m_mapNotifierConnection +=
    m_map->editorContextDidChangeNotifier.connect(editorContextDidChangeNotifier);
  m_mapNotifierConnection +=
    m_map->currentLayerDidChangeNotifier.connect(currentLayerDidChangeNotifier);
  m_mapNotifierConnection += m_map->currentMaterialNameDidChangeNotifier.connect(
    currentMaterialNameDidChangeNotifier);
  m_mapNotifierConnection +=
    m_map->selectionWillChangeNotifier.connect(selectionWillChangeNotifier);
  m_mapNotifierConnection +=
    m_map->selectionDidChangeNotifier.connect(selectionDidChangeNotifier);
  m_mapNotifierConnection +=
    m_map->dragPreviewDidChangeNotifier.connect(dragPreviewDidChangeNotifier);
  m_mapNotifierConnection += m_map->nodesWereAddedNotifier.connect(nodesWereAddedNotifier);
  m_mapNotifierConnection +=
    m_map->nodesWillBeRemovedNotifier.connect(nodesWillBeRemovedNotifier);
  m_mapNotifierConnection +=
    m_map->nodesWereRemovedNotifier.connect(nodesWereRemovedNotifier);
  m_mapNotifierConnection += m_map->nodesWillChangeNotifier.connect(nodesWillChangeNotifier);
  m_mapNotifierConnection += m_map->nodesDidChangeNotifier.connect(nodesDidChangeNotifier);
  m_mapNotifierConnection +=
    m_map->nodeVisibilityDidChangeNotifier.connect(nodeVisibilityDidChangeNotifier);
  m_mapNotifierConnection +=
    m_map->nodeLockingDidChangeNotifier.connect(nodeLockingDidChangeNotifier);
  m_mapNotifierConnection += m_map->groupWasOpenedNotifier.connect(groupWasOpenedNotifier);
  m_mapNotifierConnection += m_map->groupWasClosedNotifier.connect(groupWasClosedNotifier);
  m_mapNotifierConnection += m_map->materialCollectionsWillChangeNotifier.connect(
    materialCollectionsWillChangeNotifier);
  m_mapNotifierConnection += m_map->materialCollectionsDidChangeNotifier.connect(
    materialCollectionsDidChangeNotifier);
  m_mapNotifierConnection += m_map->materialUsageCountsDidChangeNotifier.connect(
    materialUsageCountsDidChangeNotifier);
  m_mapNotifierConnection += m_map->entityDefinitionsWillChangeNotifier.connect(
    entityDefinitionsWillChangeNotifier);
  m_mapNotifierConnection +=
    m_map->entityDefinitionsDidChangeNotifier.connect(entityDefinitionsDidChangeNotifier);
  m_mapNotifierConnection += m_map->modsWillChangeNotifier.connect(modsWillChangeNotifier);
  m_mapNotifierConnection += m_map->modsDidChangeNotifier.connect(modsDidChangeNotifier);
  m_mapNotifierConnection +=
    m_map->triggerVisualEffectNotifier.connect(triggerVisualEffectNotifier);

  auto& grid = m_map->grid();
  m_mapNotifierConnection += grid.gridDidChangeNotifier.connect(gridDidChangeNotifier);

  auto& commandProcessor = m_map->commandProcessor();
  m_mapNotifierConnection += commandProcessor.commandDoNotifier.connect(commandDoNotifier);
  m_mapNotifierConnection +=
    commandProcessor.commandDoneNotifier.connect(commandDoneNotifier);
  m_mapNotifierConnection +=
    commandProcessor.commandDoFailedNotifier.connect(commandDoFailedNotifier);
  m_mapNotifierConnection +=
    commandProcessor.commandUndoNotifier.connect(commandUndoNotifier);
  m_mapNotifierConnection +=
    commandProcessor.commandUndoneNotifier.connect(commandUndoneNotifier);
  m_mapNotifierConnection +=
    commandProcessor.commandUndoFailedNotifier.connect(commandUndoFailedNotifier);
  m_mapNotifierConnection +=
    commandProcessor.transactionDoneNotifier.connect(transactionDoneNotifier);
  m_mapNotifierConnection +=
    commandProcessor.transactionUndoneNotifier.connect(transactionUndoneNotifier);
  m_mapNotifierConnection += m_map->hotspotLibrary().libraryDidChangeNotifier.connect(
    hotspotLibraryDidChangeNotifier);
  m_mapNotifierConnection += m_map->hotspotLibrary().scanStartedNotifier.connect(
    hotspotLibraryScanStartedNotifier);
  m_mapNotifierConnection +=
    m_map->hotspotSessionDidChangeNotifier.connect(hotspotSessionDidChangeNotifier);
}

void MapDocument::transactionDone(
  const std::string&, const bool observable, const bool isModification)
{
  if (observable && isModification)
  {
    documentDidChangeNotifier();
  }
}

void MapDocument::transactionUndone(
  const std::string&, const bool observable, const bool isModification)
{
  if (observable && isModification)
  {
    documentDidChangeNotifier();
  }
}

void MapDocument::documentWasLoaded()
{
  m_mapRenderer = std::make_unique<render::MapRenderer>(*m_map);
}

void MapDocument::preferenceDidChange(const std::filesystem::path& path)
{
  if (!m_map)
  {
    return;
  }

  const auto& gameInfo = m_map->gameInfo();
  if (path == gameInfo.gamePathPreference.path)
  {
    m_map->setGamePath(pref(gameInfo.gamePathPreference));
    m_map->hotspotLibrary().rescan();
    return;
  }
  if (path == gameInfo.prefabPathPreference.path)
  {
    m_map->prefabLibrary().setUserRoot(pref(gameInfo.prefabPathPreference));
    return;
  }
  if (path == gameInfo.hotspotPathPreference.path)
  {
    const auto newHotspotRoot =
      mdl::HotspotLibrary::normalizeUserRoot(pref(gameInfo.hotspotPathPreference));
    if (m_map->hotspotLibrary().userRoot() != newHotspotRoot)
    {
      m_map->hotspotLibrary().setUserRoot(newHotspotRoot);
      m_map->hotspotLibrary().rescan();
    }
    return;
  }
  if (path == Preferences::AutosaveMaxBackups.path)
  {
    if (m_autosaver)
    {
      m_autosaver->setMaxBackups(
        static_cast<size_t>(std::max(1, pref(Preferences::AutosaveMaxBackups))));
    }
    return;
  }
  if (path == Preferences::ShowPointEntities.path)
  {
    m_map->editorContext().setShowPointEntities(pref(Preferences::ShowPointEntities));
  }
  else if (path == Preferences::ShowBrushes.path)
  {
    m_map->editorContext().setShowBrushes(pref(Preferences::ShowBrushes));
  }
  else if (path == Preferences::ShowPatches.path)
  {
    m_map->editorContext().setShowPatches(pref(Preferences::ShowPatches));
  }
  else if (path == Preferences::AlignmentLock.path)
  {
    m_map->editorContext().setAlignmentLock(pref(Preferences::AlignmentLock));
  }
  else if (path == Preferences::UvLock.path)
  {
    m_map->editorContext().setUvLock(pref(Preferences::UvLock));
  }
  else if (path == Preferences::HotspotKeepFitted.path)
  {
    m_map->editorContext().setHotspotKeepFitted(pref(Preferences::HotspotKeepFitted));
  }
}

void MapDocument::setBusy(const bool busy)
{
  if (busy)
  {
    if (m_busyDepth++ == 0u)
    {
      busyStateDidChangeNotifier(true);
    }
  }
  else if (m_busyDepth > 0u)
  {
    if (--m_busyDepth == 0u)
    {
      busyStateDidChangeNotifier(false);
    }
  }
}

void MapDocument::beginNudgeCommand()
{
  if (m_nudgeDepth++ == 0u)
  {
    m_nudgeStartTime = std::chrono::steady_clock::now();
  }
}

void MapDocument::endNudgeCommand()
{
  if (m_nudgeDepth > 0u && --m_nudgeDepth == 0u)
  {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - m_nudgeStartTime);
    nudgeCommandDidFinishNotifier(elapsed);
  }
}

bool MapDocument::isNudgeCommandRunning() const
{
  return m_nudgeDepth > 0u;
}

} // namespace tb::ui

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

#pragma once

#include "base/Notifier.h"
#include "base/NotifierConnection.h"
#include "base/Result.h"
#include "mdl/PointTrace.h"

#include "vm/bbox.h"
#include "vm/polygon.h"

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace kdl
{
class task_manager;
} // namespace kdl

namespace tb
{
class Logger;
class LoggingHub;

namespace gl
{
class ResourceId;
class ResourceManager;
} // namespace gl

namespace mdl
{
struct AasEdgePick;
class Autosaver;
class Command;
class Map;
class Node;
class PickResult;
class UndoableCommand;

enum class MapFormat;
enum class VisualEffect;

struct EnvironmentConfig;
struct GameConfig;
struct GameInfo;
struct SelectionChange;
} // namespace mdl

namespace render
{
class AasOverlayRenderer;
class MapRenderer;
} // namespace render

namespace ui
{
struct AasPickedAreas;
class AsyncTaskRunner;
class CachingLogger;

struct PointFile
{
  mdl::PointTrace trace;
  std::filesystem::path path;
};

struct PortalFile
{
  std::vector<vm::polygon3f> portals;
  std::filesystem::path path;
};

class MapDocument
{
public:
  static const vm::bbox3d DefaultWorldBounds;

  /**
   * Returns the hard world bounds for new and opened documents of the given game: the
   * smallest box that contains both DefaultWorldBounds and the game's soft map bounds,
   * or DefaultWorldBounds if the game declares no soft map bounds or declares ones with a
   * non-finite coordinate or a min that exceeds its max. A game whose world is larger
   * than the default bounds (and says so by way of its soft map bounds) thereby gets a
   * hard bound that does not clip its brushes.
   */
  static vm::bbox3d worldBoundsForGame(const mdl::GameConfig& gameConfig);

  Notifier<> documentWasLoadedNotifier;
  Notifier<> documentWasSavedNotifier;
  Notifier<const std::filesystem::path&, const Error&> documentSaveFailedNotifier;
  Notifier<> documentDidChangeNotifier;

  Notifier<> modificationStateDidChangeNotifier;

  Notifier<> editorContextDidChangeNotifier;
  Notifier<> currentLayerDidChangeNotifier;
  Notifier<> currentMaterialNameDidChangeNotifier;
  Notifier<> hotspotLibraryDidChangeNotifier;
  Notifier<> hotspotLibraryScanStartedNotifier;
  Notifier<> hotspotSessionDidChangeNotifier;

  Notifier<> selectionWillChangeNotifier;
  Notifier<const mdl::SelectionChange&> selectionDidChangeNotifier;
  Notifier<> dragPreviewDidChangeNotifier;
  Notifier<bool> busyStateDidChangeNotifier;
  Notifier<std::chrono::milliseconds> nudgeCommandDidFinishNotifier;

  Notifier<const std::vector<mdl::Node*>&> nodesWereAddedNotifier;
  Notifier<const std::vector<mdl::Node*>&> nodesWillBeRemovedNotifier;
  Notifier<const std::vector<mdl::Node*>&> nodesWereRemovedNotifier;
  Notifier<const std::vector<mdl::Node*>&> nodesWillChangeNotifier;
  Notifier<const std::vector<mdl::Node*>&> nodesDidChangeNotifier;

  Notifier<const std::vector<mdl::Node*>&> nodeVisibilityDidChangeNotifier;
  Notifier<const std::vector<mdl::Node*>&> nodeLockingDidChangeNotifier;

  Notifier<> groupWasOpenedNotifier;
  Notifier<> groupWasClosedNotifier;

  Notifier<const std::vector<gl::ResourceId>&> resourcesWereProcessedNotifier;

  Notifier<> materialCollectionsWillChangeNotifier;
  Notifier<> materialCollectionsDidChangeNotifier;

  Notifier<> materialUsageCountsDidChangeNotifier;

  Notifier<> entityDefinitionsWillChangeNotifier;
  Notifier<> entityDefinitionsDidChangeNotifier;

  Notifier<> modsWillChangeNotifier;
  Notifier<> modsDidChangeNotifier;

  Notifier<mdl::VisualEffect> triggerVisualEffectNotifier;

  Notifier<> gridDidChangeNotifier;

  Notifier<mdl::Command&> commandDoNotifier;
  Notifier<mdl::Command&> commandDoneNotifier;
  Notifier<mdl::Command&> commandDoFailedNotifier;
  Notifier<mdl::UndoableCommand&> commandUndoNotifier;
  Notifier<mdl::UndoableCommand&> commandUndoneNotifier;
  Notifier<mdl::UndoableCommand&> commandUndoFailedNotifier;
  Notifier<const std::string&, bool, bool> transactionDoneNotifier;
  Notifier<const std::string&, bool, bool> transactionUndoneNotifier;

  Notifier<> pointFileWasLoadedNotifier;
  Notifier<> pointFileWasUnloadedNotifier;

  Notifier<> portalFileWasLoadedNotifier;
  Notifier<> portalFileWasUnloadedNotifier;

  // Phase 2C K5: the AAS panel's overlay was loaded, changed or unloaded (the views repaint)
  Notifier<> aasOverlayDidChangeNotifier;
  // Phase 2C K5: the AAS panel asks the map views to show a place: the 3D view looks at it
  // from above, the 2D views centre it (Phase 2C K5 fix2: from the given distance back and up)
  Notifier<const vm::vec3f&, float> aasOverlayPlaceRequestNotifier;
  // Phase 2C H3: the AAS panel's edge pick mode was turned on or off, and a click in a map
  // view picked a floor edge in it (null: no edge near the click)
  Notifier<bool> aasEdgePickModeDidChangeNotifier;
  Notifier<const mdl::AasEdgePick*> aasEdgeWasPickedNotifier;
  // Phase 2C H4: the AAS panel's area pick mode was turned on or off, and a click or a
  // drag in a map view picked floor areas in it
  Notifier<bool> aasAreaPickModeDidChangeNotifier;
  Notifier<const AasPickedAreas&> aasAreasWerePickedNotifier;

private:
  // pointer so that MapDocument can be moveable
  kdl::task_manager* m_taskManager;
  gl::ResourceManager* m_resourceManager;
  std::unique_ptr<LoggingHub> m_loggingHub;

  std::unique_ptr<mdl::Map> m_map;
  std::unique_ptr<mdl::Autosaver> m_autosaver;

  std::optional<PointFile> m_pointFile;
  std::optional<PortalFile> m_portalFile;

  std::unique_ptr<render::MapRenderer> m_mapRenderer;
  // Phase 2C K5: null while the AAS panel has no overlay loaded; nothing is drawn then
  std::unique_ptr<render::AasOverlayRenderer> m_aasOverlayRenderer;
  // Phase 2C H3: while on, a left click in a map view picks an AAS floor edge
  bool m_aasEdgePickMode = false;
  // Phase 2C H4: while on, a left click or drag in a map view picks AAS floor areas
  bool m_aasAreaPickMode = false;
  size_t m_busyDepth = 0u;
  size_t m_nudgeDepth = 0u;
  std::chrono::steady_clock::time_point m_nudgeStartTime{};

  NotifierConnection m_notifierConnection;
  NotifierConnection m_mapNotifierConnection;

public:
  explicit MapDocument(
    kdl::task_manager& taskManager, gl::ResourceManager& resourceManager);

  MapDocument(MapDocument&&) noexcept;
  MapDocument& operator=(MapDocument&&) noexcept;

  static Result<std::unique_ptr<MapDocument>> createDocument(
    const mdl::EnvironmentConfig& environmentConfig,
    const mdl::GameInfo& gameInfo,
    mdl::MapFormat mapFormat,
    const vm::bbox3d& worldBounds,
    kdl::task_manager& taskManager,
    gl::ResourceManager& resourceManager);

  static Result<std::unique_ptr<MapDocument>> loadDocument(
    const mdl::EnvironmentConfig& environmentConfig,
    const mdl::GameInfo& gameInfo,
    mdl::MapFormat mapFormat,
    const vm::bbox3d& worldBounds,
    std::filesystem::path path,
    kdl::task_manager& taskManager,
    gl::ResourceManager& resourceManager);

  static std::unique_ptr<MapDocument> createPlaceholder(
    const mdl::EnvironmentConfig& environmentConfig,
    const mdl::GameInfo& gameInfo,
    mdl::MapFormat mapFormat,
    const vm::bbox3d& worldBounds,
    kdl::task_manager& taskManager,
    gl::ResourceManager& resourceManager);

  void installLoadedMap(std::unique_ptr<mdl::Map> map);

  ~MapDocument();

  Result<void> create(
    const mdl::EnvironmentConfig& environmentConfig,
    const mdl::GameInfo& gameInfo,
    mdl::MapFormat mapFormat,
    const vm::bbox3d& worldBounds);

  Result<void> load(
    const mdl::EnvironmentConfig& environmentConfig,
    const mdl::GameInfo& gameInfo,
    mdl::MapFormat mapFormat,
    const vm::bbox3d& worldBounds,
    std::filesystem::path path);

  Result<void> reload();

  void triggerAutosave();

private:
  void setMap(std::unique_ptr<mdl::Map>);

  void updateMapFromPreferences();

public: // accessors and such
  mdl::Map& map();
  const mdl::Map& map() const;

  render::MapRenderer& mapRenderer();
  const render::MapRenderer& mapRenderer() const;

  Logger& logger();
  void setTargetLogger(Logger* parentLogger);

  struct ScopedBusy
  {
    MapDocument& document;
    bool active;
    explicit ScopedBusy(MapDocument& doc, const bool enabled = true)
      : document{doc}
      , active{enabled}
    {
      if (active)
      {
        document.setBusy(true);
      }
    }
    ~ScopedBusy()
    {
      if (active)
      {
        document.setBusy(false);
      }
    }
    ScopedBusy(const ScopedBusy&) = delete;
    ScopedBusy& operator=(const ScopedBusy&) = delete;
  };
  void setBusy(bool busy);

  struct ScopedNudgeCommand
  {
    MapDocument& document;
    explicit ScopedNudgeCommand(MapDocument& doc)
      : document{doc}
    {
      document.beginNudgeCommand();
    }
    ~ScopedNudgeCommand() { document.endNudgeCommand(); }
    ScopedNudgeCommand(const ScopedNudgeCommand&) = delete;
    ScopedNudgeCommand& operator=(const ScopedNudgeCommand&) = delete;
  };
  void beginNudgeCommand();
  void endNudgeCommand();
  bool isNudgeCommandRunning() const;

public: // point file management
  mdl::PointTrace* pointTrace();
  void loadPointFile(std::filesystem::path path);
  bool isPointFileLoaded() const;
  bool canReloadPointFile() const;
  void reloadPointFile();
  void unloadPointFile();

public: // portal file management
  const std::vector<vm::polygon3f>* portals() const;
  void loadPortalFile(std::filesystem::path path);
  bool isPortalFileLoaded() const;
  bool canReloadPortalFile() const;
  void reloadPortalFile();
  void unloadPortalFile();

public: // AAS overlay (Phase 2C K5), set by the AAS panel and drawn by the map views
  render::AasOverlayRenderer* aasOverlayRenderer();
  const render::AasOverlayRenderer* aasOverlayRenderer() const; // Phase 2C H3
  void setAasOverlayRenderer(std::unique_ptr<render::AasOverlayRenderer> renderer);
  void requestAasOverlayPlace(const vm::vec3f& place, float distance = 128.0f);
  // Phase 2C H3: the edge pick mode (on only while an overlay is loaded), and the pick
  bool aasEdgePickMode() const;
  void setAasEdgePickMode(bool on);
  void aasEdgeWasPicked(const mdl::AasEdgePick* pick);
  // Phase 2C H4: the area pick mode (on only while an overlay is loaded, never together
  // with the edge pick mode), and the pick
  bool aasAreaPickMode() const;
  void setAasAreaPickMode(bool on);
  void aasAreasWerePicked(const AasPickedAreas& pick);

private: // observers
  void connectObservers();
  void connectMapObservers();

  void transactionDone(const std::string& name, bool observable, bool isModification);
  void transactionUndone(const std::string& name, bool observable, bool isModification);
  void documentWasLoaded();
  void preferenceDidChange(const std::filesystem::path& preferencePath);
};

} // namespace ui
} // namespace tb

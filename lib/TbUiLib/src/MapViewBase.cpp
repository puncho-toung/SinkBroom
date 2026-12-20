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

#include "ui/MapViewBase.h"

#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QDebug>
#include <QMenu>
#include <QMimeData>
#include <QPointer>
#include <QShortcut>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QtGlobal>

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "gl/AttrString.h"
#include "gl/Camera.h"
#include "gl/FontDescriptor.h"
#include "gl/FontManager.h"
#include "gl/GlInterface.h"
#include "gl/GlManager.h"
#include "gl/MaterialManager.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityDefinition.h"
#include "mdl/EntityDefinitionGroup.h"
#include "mdl/EntityDefinitionManager.h"
#include "mdl/EntityDefinitionUtils.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityProperties.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Brushes.h"
#include "mdl/Map_Entities.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Layers.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Patches.h"
#include "mdl/Map_Selection.h"
#include "mdl/Map_World.h"
#include "mdl/ModelUtils.h"
#include "mdl/PatchNode.h"
#include "mdl/PointTrace.h"
#include "mdl/Transaction.h"
#include "mdl/UpdateBrushFaceAttributes.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/AasOverlayRenderer.h"
#include "render/Compass.h"
#include "render/LightVolumeRenderer.h"
#include "render/MapRenderer.h"
#include "render/PrimitiveRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "ui/ActionExecutionContext.h"
#include "ui/ActionManager.h"
#include "ui/AnimationManager.h"
#include "ui/AppController.h"
#include "ui/AssembleBrushTool.h"
#include "ui/AssemblePatchTool.h"
#include "ui/BendTool.h"
#include "ui/ClipTool.h"
#include "ui/Console.h"
#include "ui/DrawShapeTool.h"
#include "ui/DrawShapeToolExtensionKind.h"
#include "ui/EnableDisableTagCallback.h"
#include "ui/EntityInspector.h"
#include "ui/FaceInspector.h"
#include "ui/FlashSelectionAnimation.h"
#include "ui/ImageUtils.h"
#include "ui/IssueBrowser.h"
#include "ui/MapDocument.h"
#include "ui/MapInspector.h"
#include "ui/MapViewActivationTracker.h"
#include "ui/MapViewToolBox.h"
#include "ui/MapWindow.h"
#include "ui/MaterialAssemblerWidget.h"
#include "ui/PatchCollision.h"
#include "ui/QPathUtils.h"
#include "ui/QKeySequenceUtils.h"
#include "ui/RadialMenuConfig.h"
#include "ui/RadialMenuWidget.h"
#include "ui/RotateTool.h"
#include "ui/SculptPaintTool.h"
#include "ui/SelectionTool.h"
#include "ui/SidebarManager.h"
#include "ui/SidebarPanel.h"
#include "ui/SignalDelayer.h"
#include "ui/ToolDescriptor.h"

#include "kd/contracts.h"
#include "kd/path_utils.h"
#include "kd/ranges/to.h"
#include "kd/string_compare.h"
#include "kd/string_format.h"
#include "kd/vector_utils.h"

#include "vm/polygon.h"
#include "vm/util.h"

#include <fmt/format.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <ranges>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <sys/sysctl.h>
#elif defined(__linux__)
#include <fstream>
#include <unistd.h>
#endif

namespace tb::ui
{
namespace
{

/**
 * Whether any of the given added or removed nodes is or may hold a light entity: any
 * node but a brush or a patch.
 */
bool mayContainLights(const std::vector<mdl::Node*>& nodes)
{
  return std::ranges::any_of(nodes, [](const auto* node) {
    return !dynamic_cast<const mdl::BrushNode*>(node)
           && !dynamic_cast<const mdl::PatchNode*>(node);
  });
}

render::LightVolumeVisibility lightVolumeVisibility()
{
  const auto& visibility = pref(Preferences::ShowLightVolumes);
  if (visibility == Preferences::ShowLightVolumesOff)
  {
    return render::LightVolumeVisibility::Off;
  }
  if (visibility == Preferences::ShowLightVolumesAll)
  {
    return render::LightVolumeVisibility::All;
  }
  return render::LightVolumeVisibility::Selected;
}

template <typename FaceFn, typename PatchFn>
void applySurfaceUvAction(
  mdl::Map& map,
  const std::string& transactionName,
  const bool hasFaces,
  FaceFn&& faceFn,
  PatchFn&& patchFn)
{
  const bool hasPatches = !map.selection().allPatches().empty();
  if (hasFaces && hasPatches)
  {
    auto transaction = mdl::Transaction{map, transactionName};
    faceFn();
    patchFn();
    transaction.commit();
  }
  else if (hasFaces)
  {
    faceFn();
  }
  else if (hasPatches)
  {
    patchFn();
  }
}

struct MemorySample
{
  uint64_t processBytes = 0u;
  uint64_t systemRamBytes = 0u;
};

uint64_t querySystemRamBytes()
{
  static const uint64_t totalRam = []() -> uint64_t {
#ifdef _WIN32
    MEMORYSTATUSEX memStatus{};
    memStatus.dwLength = sizeof(memStatus);
    if (GlobalMemoryStatusEx(&memStatus))
    {
      return static_cast<uint64_t>(memStatus.ullTotalPhys);
    }
    return 0u;
#elif defined(__APPLE__)
    uint64_t memSize = 0u;
    size_t len = sizeof(memSize);
    int mib[2] = {CTL_HW, HW_MEMSIZE};
    if (sysctl(mib, 2, &memSize, &len, nullptr, 0) == 0)
    {
      return memSize;
    }
    return 0u;
#elif defined(__linux__)
    const long pages = sysconf(_SC_PHYS_PAGES);
    const long pageSize = sysconf(_SC_PAGE_SIZE);
    if (pages > 0 && pageSize > 0)
    {
      return static_cast<uint64_t>(pages) * static_cast<uint64_t>(pageSize);
    }
    return 0u;
#else
    return 0u;
#endif
  }();
  return totalRam;
}

uint64_t queryProcessMemoryBytes()
{
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS counters{};
  counters.cb = sizeof(counters);
  if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
  {
    return static_cast<uint64_t>(counters.WorkingSetSize);
  }
  return 0u;
#elif defined(__APPLE__)
  mach_task_basic_info info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (
    task_info(
      mach_task_self(),
      MACH_TASK_BASIC_INFO,
      reinterpret_cast<task_info_t>(&info),
      &count)
    == KERN_SUCCESS)
  {
    return static_cast<uint64_t>(info.resident_size);
  }
  return 0u;
#elif defined(__linux__)
  auto statm = std::ifstream{"/proc/self/statm"};
  uint64_t sizePages = 0u;
  uint64_t rssPages = 0u;
  if (statm >> sizePages >> rssPages)
  {
    const long pageSize = sysconf(_SC_PAGE_SIZE);
    if (pageSize > 0)
    {
      return rssPages * static_cast<uint64_t>(pageSize);
    }
  }
  return 0u;
#else
  return 0u;
#endif
}

MemorySample sampleEditorMemoryThrottled()
{
  using Clock = std::chrono::steady_clock;
  static auto lastSampleTime = Clock::time_point{};
  static auto cachedSample = MemorySample{};

  const auto now = Clock::now();
  if (
    lastSampleTime == Clock::time_point{}
    || (now - lastSampleTime) >= std::chrono::seconds{1})
  {
    cachedSample.processBytes = queryProcessMemoryBytes();
    cachedSample.systemRamBytes = querySystemRamBytes();
    lastSampleTime = now;
  }
  return cachedSample;
}

std::string formatBytesShort(const uint64_t bytes)
{
  constexpr double MiB = 1024.0 * 1024.0;
  constexpr double GiB = 1024.0 * MiB;
  if (static_cast<double>(bytes) >= GiB)
  {
    return fmt::format("{:.1f} GB", static_cast<double>(bytes) / GiB);
  }
  return fmt::format("{} MB", static_cast<uint64_t>(std::llround(static_cast<double>(bytes) / MiB)));
}

std::string formatMemoryCounter(const uint64_t processBytes, const uint64_t maxBytes)
{
  if (maxBytes == 0u)
  {
    return fmt::format("{}/?", formatBytesShort(processBytes));
  }
  return fmt::format("{}/{}", formatBytesShort(processBytes), formatBytesShort(maxBytes));
}

const mdl::EntityDefinition* findQuickPointEntityDefinition(
  const mdl::EntityDefinitionManager& manager, const bool isLight)
{
  const mdl::EntityDefinition* best = nullptr;
  int bestRank = 100;

  for (const auto& def : manager.definitions())
  {
    if (mdl::getType(def) != mdl::EntityDefinitionType::Point || !def.pointEntityDefinition)
    {
      continue;
    }

    int rank = 100;
    if (isLight)
    {
      if (kdl::ci::str_is_equal(def.name, "light"))
      {
        return &def;
      }
      if (kdl::ci::str_is_equal(def.name, "idLight"))
      {
        rank = 1;
      }
      else if (kdl::ci::str_is_prefix(def.name, "light_"))
      {
        rank = 2;
      }
    }
    else
    {
      if (kdl::ci::str_is_equal(def.name, "speaker"))
      {
        return &def;
      }
      if (kdl::ci::str_is_equal(def.name, "idSound"))
      {
        rank = 1;
      }
      else if (kdl::ci::str_is_equal(def.name, "ambient_sound"))
      {
        rank = 2;
      }
      else if (kdl::ci::str_is_prefix(def.name, "sound_"))
      {
        rank = 3;
      }
    }

    if (
      rank < bestRank
      || (rank == bestRank && best && kdl::ci::str_compare(def.name, best->name) < 0))
    {
      best = &def;
      bestRank = rank;
    }
  }

  return best;
}

} // namespace

const int MapViewBase::DefaultCameraAnimationDuration = 250;

MapViewBase::MapViewBase(
  AppController& appController, MapDocument& document, MapViewToolBox& toolBox)
  : RenderView{appController}
  , m_appController{appController}
  , m_document{document}
  , m_toolBox{toolBox}
  , m_animationManager{std::make_unique<AnimationManager>(this)}
  , m_lightVolumeRenderer{std::make_unique<render::LightVolumeRenderer>()}
  , m_updateActionStatesSignalDelayer{new SignalDelayer{this}}
  , m_actionCache{document}
{
  setToolBox(toolBox);
  bindEvents();
  connectObservers();

  setAcceptDrops(true);
}

void MapViewBase::setCompass(std::unique_ptr<render::Compass> compass)
{
  m_compass = std::move(compass);
}

void MapViewBase::mapViewBaseVirtualInit()
{
  createActionsAndUpdatePicking();
}

MapViewBase::~MapViewBase()
{
  // Deleting m_compass will access the VBO so we need to be current
  // see: http://doc.qt.io/qt-5/qopenglwidget.html#resource-initialization-and-cleanup
  makeCurrent();
}

void MapViewBase::setIsCurrent(const bool isCurrent)
{
  m_isCurrent = isCurrent;
}

void MapViewBase::bindEvents()
{
  connect(
    m_updateActionStatesSignalDelayer,
    &SignalDelayer::processSignal,
    this,
    &MapViewBase::updateActionStates);
}

void MapViewBase::connectObservers()
{
  m_notifierConnection +=
    m_document.documentWasLoadedNotifier.connect(this, &MapViewBase::documentWasLoaded);
  m_notifierConnection +=
    m_document.documentDidChangeNotifier.connect(this, &MapViewBase::documentDidChange);
  m_notifierConnection +=
    m_document.selectionDidChangeNotifier.connect(this, &MapViewBase::selectionDidChange);
  m_notifierConnection +=
    m_document.nodesWereAddedNotifier.connect(this, &MapViewBase::nodesWereAdded);
  m_notifierConnection += m_document.nodesWillBeRemovedNotifier.connect(
    this, &MapViewBase::nodesWillBeRemoved);
  m_notifierConnection +=
    m_document.nodesWereRemovedNotifier.connect(this, &MapViewBase::nodesWereRemoved);
  m_notifierConnection +=
    m_document.nodesDidChangeNotifier.connect(this, &MapViewBase::nodesDidChange);

  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect(
    this, &MapViewBase::materialCollectionsDidChange);
  m_notifierConnection += m_document.entityDefinitionsDidChangeNotifier.connect(
    this, &MapViewBase::entityDefinitionsDidChange);
  m_notifierConnection +=
    m_document.modsDidChangeNotifier.connect(this, &MapViewBase::modsDidChange);
  m_notifierConnection += m_document.editorContextDidChangeNotifier.connect(
    this, &MapViewBase::editorContextDidChange);
  m_notifierConnection += m_document.nodeVisibilityDidChangeNotifier.connect(
    this, &MapViewBase::nodeVisibilityDidChange);
  m_notifierConnection += m_document.nodeLockingDidChangeNotifier.connect(
    this, &MapViewBase::nodeLockingDidChange);
  m_notifierConnection +=
    m_document.pointFileWasLoadedNotifier.connect(this, &MapViewBase::pointFileDidChange);
  m_notifierConnection += m_document.pointFileWasUnloadedNotifier.connect(
    this, &MapViewBase::pointFileDidChange);
  m_notifierConnection += m_document.portalFileWasLoadedNotifier.connect(
    this, &MapViewBase::portalFileDidChange);
  m_notifierConnection += m_document.portalFileWasUnloadedNotifier.connect(
    this, &MapViewBase::portalFileDidChange);
  m_notifierConnection += m_document.aasOverlayDidChangeNotifier.connect(
    this, &MapViewBase::aasOverlayDidChange);
  m_notifierConnection += m_document.aasOverlayPlaceRequestNotifier.connect(
    this, &MapViewBase::aasOverlayPlaceWasRequested);

  m_notifierConnection +=
    m_document.gridDidChangeNotifier.connect(this, &MapViewBase::gridDidChange);

  m_notifierConnection +=
    m_toolBox.toolActivatedNotifier.connect(this, &MapViewBase::toolChanged);
  m_notifierConnection +=
    m_toolBox.toolDeactivatedNotifier.connect(this, &MapViewBase::toolChanged);
  m_notifierConnection += m_toolBox.clipTool().volumeDidChangeNotifier.connect(
    [this]() { updateActionStatesDelayed(); });
  m_notifierConnection +=
    m_toolBox.drawShapeTool().pendingShapeVolumeDidChangeNotifier.connect(
      [this]() { updateActionStatesDelayed(); });

  auto& prefs = PreferenceManager::instance();
  m_notifierConnection +=
    prefs.preferenceDidChangeNotifier.connect(this, &MapViewBase::preferenceDidChange);
}

/**
 * Full re-initialization of QActions and picking state.
 */
void MapViewBase::createActionsAndUpdatePicking()
{
  createActions();
  updateActionStates();
  invalidatePickResult();
}

void MapViewBase::documentWasLoaded()
{
  // the old map is gone, and the light volumes forget its nodes
  m_lightVolumeRenderer->invalidate();
  m_patchCollisionCache.clear();
  createActionsAndUpdatePicking();
  update();
}

void MapViewBase::documentDidChange()
{
  invalidatePickResult();
  updateActionStatesDelayed();
  update();
}

void MapViewBase::selectionDidChange(const mdl::SelectionChange&)
{
  m_lightVolumeRenderer->invalidateSelection();
  invalidatePickResult();
  updateActionStatesDelayed();
  update();
}

void MapViewBase::nodesWereAdded(const std::vector<mdl::Node*>& nodes)
{
  if (mayContainLights(nodes))
  {
    m_lightVolumeRenderer->invalidate();
  }
}

void MapViewBase::nodesWillBeRemoved(const std::vector<mdl::Node*>&)
{
  invalidatePickResult();
}

void MapViewBase::nodesWereRemoved(const std::vector<mdl::Node*>& nodes)
{
  if (mayContainLights(nodes))
  {
    m_lightVolumeRenderer->invalidate();
  }
}

void MapViewBase::nodesDidChange(const std::vector<mdl::Node*>& nodes)
{
  // only when a light is among the nodes
  m_lightVolumeRenderer->nodesDidChange(nodes);
}

void MapViewBase::toolChanged(Tool&)
{
  invalidatePickResult();
  updateActionStatesDelayed();
  update();
}

bool MapViewBase::shouldUpdatePickResultOnRender() const
{
  return underMouse() || hasFocus() || m_toolBox.dragging();
}

void MapViewBase::materialCollectionsDidChange()
{
  update();
}

void MapViewBase::entityDefinitionsDidChange()
{
  // whether an entity is a light depends on its definition
  m_lightVolumeRenderer->invalidate();
  createActions();
}

void MapViewBase::modsDidChange()
{
  update();
}

void MapViewBase::editorContextDidChange()
{
  m_lightVolumeRenderer->invalidate();
  update();
}

void MapViewBase::nodeVisibilityDidChange(const std::vector<mdl::Node*>&)
{
  m_lightVolumeRenderer->invalidate();
  update();
}

void MapViewBase::nodeLockingDidChange(const std::vector<mdl::Node*>&)
{
  update();
}

void MapViewBase::gridDidChange()
{
  update();
}

void MapViewBase::pointFileDidChange()
{
  update();
}

void MapViewBase::portalFileDidChange()
{
  invalidatePortalFileRenderer();
  update();
}

void MapViewBase::aasOverlayDidChange()
{
  update();
}

void MapViewBase::aasOverlayPlaceWasRequested(const vm::vec3f& place, const float distance)
{
  moveCameraToShowPlace(place, distance);
}

void MapViewBase::preferenceDidChange(const std::filesystem::path& path)
{
  if (path == Preferences::RendererFontSize.path)
  {
    fontManager().clearCache();
  }

  if (
    path == Preferences::ShowLightVolumes.path
    || path == Preferences::LightVolumeAlpha.path
    || path == Preferences::LightVolumeShells.path)
  {
    m_lightVolumeRenderer->invalidate();
  }

  if (m_actionPrefPaths.contains(path))
  {
    auto updatedInPlace = false;
    for (auto& [shortcut, action] : m_shortcuts)
    {
      if (action->preference().path == path)
      {
        const auto& keySequences = pref(action->preference());
        if (!keySequences.empty())
        {
          shortcut->setKeys(
            keySequences | std::views::transform(toQKeySequence)
            | kdl::ranges::to<QList>());
          updatedInPlace = true;
        }
        break;
      }
    }
    if (!updatedInPlace)
    {
      createActions();
      updateActionStates();
    }
  }

  if (
    !kdl::path_has_prefix(path, "Controls/Camera") || path == Preferences::CameraFov.path)
  {
    update();
  }
}

void MapViewBase::createActions()
{
  // Destroy existing QShortcuts via the weak references in m_shortcuts
  for (auto& [shortcut, action] : m_shortcuts)
  {
    unused(action);
    delete shortcut;
  }
  m_shortcuts.clear();
  m_actionPrefPaths.clear();
  m_shortcutsDisabledWhenUnfocused = false;

  auto visitor = [this](const Action& action) {
    m_actionPrefPaths.insert(action.preference().path);
    const auto& keySequences = pref(action.preference());
    if (keySequences.empty())
    {
      return;
    }

    auto* shortcut = new QShortcut{this};
    shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    shortcut->setKeys(
      keySequences | std::views::transform(toQKeySequence) | kdl::ranges::to<QList>());
    connect(
      shortcut, &QShortcut::activated, this, [this, &action] { triggerAction(action); });
    connect(shortcut, &QShortcut::activatedAmbiguously, this, [this, &action] {
      triggerAmbiguousAction(QString::fromStdString(action.label()));
    });
    m_shortcuts.emplace_back(shortcut, &action);
  };

  const auto& actionManager = m_appController.actionManager();
  // We don't create a QShortcut for actions whose key binding is handled
  // by the menu or toolbar since they would conflict.
  actionManager.visitMapViewActions(visitor);

  m_actionCache.visitTagActions(actionManager, visitor);
  m_actionCache.visitEntityDefinitionActions(actionManager, visitor);
}

void MapViewBase::updateActionBindings()
{
  for (auto& [shortcut, action] : m_shortcuts)
  {
    shortcut->setKeys(
      pref(action->preference()) | std::views::transform(toQKeySequence)
      | kdl::ranges::to<QList>());
  }
}

void MapViewBase::updateActionStates()
{
  if (!hasFocus())
  {
    if (m_shortcutsDisabledWhenUnfocused)
    {
      return;
    }
    for (auto& [shortcut, action] : m_shortcuts)
    {
      unused(action);
      shortcut->setEnabled(false);
    }
    m_shortcutsDisabledWhenUnfocused = true;
    return;
  }

  m_shortcutsDisabledWhenUnfocused = false;
  auto* mapWindow = dynamic_cast<MapWindow*>(window());
  auto context = ActionExecutionContext{m_appController, mapWindow, this};
  for (auto& [shortcut, action] : m_shortcuts)
  {
    shortcut->setEnabled(action->enabled(context));
  }
}

void MapViewBase::updateActionStatesDelayed()
{
  m_updateActionStatesSignalDelayer->queueSignal();
}

void MapViewBase::triggerAction(const Action& action)
{
  auto* mapWindow = dynamic_cast<MapWindow*>(window());
  auto context = ActionExecutionContext{m_appController, mapWindow, this};
  action.execute(context);
}

void MapViewBase::triggerAmbiguousAction(const QString& label)
{
  qDebug() << "Ambiguous action triggered: " << label;
}

void MapViewBase::move(const vm::direction direction)
{
  if (m_toolBox.dragging())
  {
    return;
  }

  if (
    m_toolBox.clipToolActive() && !m_toolBox.clipTool().hasActiveSubOperation()
    && m_toolBox.clipTool().hasPendingSelectionSwap())
  {
    m_toolBox.clipTool().flushPendingSelectionSwap();
  }

  if ((actionContext() & ActionContext::ClipTool) != 0)
  {
    if (m_toolBox.clipTool().hasVolume() && !m_toolBox.clipTool().dragging())
    {
      moveClipVolume(direction);
    }
    else if (
      (actionContext() & ActionContext::NodeSelection) != 0
      && !m_toolBox.clipTool().dragging())
    {
      moveObjects(direction);
    }
  }
  else if ((actionContext() & ActionContext::BendTool) != 0)
  {
    if (!m_toolBox.bendTool().dragging() && m_toolBox.bendTool().hasSelectedHandle())
    {
      moveBendHandle(direction);
    }
  }
  else if ((actionContext() & ActionContext::AnyNodeHandleTool) != 0)
  {
    moveNodeHandles(direction);
  }
  else if ((actionContext() & ActionContext::RotateTool) != 0)
  {
    moveRotationCenter(direction);
  }
  else if ((actionContext() & ActionContext::NodeSelection) != 0)
  {
    moveObjects(direction);
  }
}

void MapViewBase::moveRotationCenter(const vm::direction direction)
{
  const auto& map = m_document.map();
  const auto& grid = map.grid();
  const auto delta = moveDirection(direction) * double(grid.actualSize());
  m_toolBox.moveRotationCenter(delta);
  update();
}

void MapViewBase::moveBendHandle(const vm::direction direction)
{
  const auto& map = m_document.map();
  const auto& grid = map.grid();
  const auto delta = moveDirection(direction) * double(grid.actualSize());
  m_toolBox.moveBendHandle(delta);
  update();
}

void MapViewBase::moveClipVolume(const vm::direction direction)
{
  const auto& map = m_document.map();
  const auto& grid = map.grid();
  const double step =
    m_toolBox.clipTool().snapToGrid() ? double(grid.actualSize()) : 1.0;
  const auto delta = moveDirection(direction) * step;
  m_toolBox.moveClipVolume(delta);
  update();
}

void MapViewBase::moveNodeHandles(const vm::direction direction)
{
  const auto& map = m_document.map();
  const auto& grid = map.grid();
  const auto delta = moveDirection(direction) * double(grid.actualSize());
  m_toolBox.moveNodeHandles(delta);
}

void MapViewBase::moveObjects(const vm::direction direction)
{
  if (m_toolBox.dragging())
  {
    return;
  }

  const auto nudge = MapDocument::ScopedNudgeCommand{m_document};

  auto& map = m_document.map();
  const auto& grid = map.grid();
  const auto delta = moveDirection(direction) * double(grid.actualSize());

  // a spot light's clicked base takes the step as a shear of its far cap (D68)
  if (!m_toolBox.nudgeLightVolumeElement(delta))
  {
    const auto allowCompact =
      map.selection().allBrushes().size()
      > static_cast<size_t>(pref(Preferences::PictureDragThreshold));
    const auto busy = MapDocument::ScopedBusy{m_document, allowCompact};
    translateSelection(map, delta, allowCompact);
  }
}

void MapViewBase::duplicateObjects()
{
  auto& map = m_document.map();
  if (map.selection().hasNodes())
  {
    duplicateSelectedNodes(map);
  }
}

void MapViewBase::duplicateAndMoveObjects(const vm::direction direction)
{
  if (m_toolBox.dragging())
  {
    return;
  }

  if (
    m_toolBox.clipToolActive() && m_toolBox.clipTool().hasPendingSelectionSwap())
  {
    m_toolBox.clipTool().flushPendingSelectionSwap();
  }

  const auto nudge = MapDocument::ScopedNudgeCommand{m_document};

  auto& map = m_document.map();
  auto transaction = mdl::Transaction{map};
  duplicateObjects();
  moveObjects(direction);
  transaction.commit();
}

void MapViewBase::rotate(const vm::rotation_axis axisSpec, const bool clockwise)
{
  if (m_toolBox.dragging())
  {
    return;
  }

  if (
    m_toolBox.clipToolActive() && m_toolBox.clipTool().hasPendingSelectionSwap())
  {
    m_toolBox.clipTool().flushPendingSelectionSwap();
  }

  const auto nudge = MapDocument::ScopedNudgeCommand{m_document};

  auto& map = m_document.map();
  if (m_toolBox.rotateToolActive())
  {
    if (!m_toolBox.rotateTool().hasTransformTarget())
    {
      return;
    }

    const auto axis = rotationAxis(axisSpec, clockwise);
    const auto angle = vm::abs(m_toolBox.rotateToolAngle());
    const auto center = m_toolBox.rotateToolCenter();
    m_toolBox.rotateTool().applyFixedRotation(center, axis, angle);
  }
  else if (const auto& bounds = map.selectionBounds())
  {
    const auto axis = rotationAxis(axisSpec, clockwise);
    const auto angle = vm::Cd::half_pi();

    const auto& grid = map.grid();
    const auto center = grid.referencePoint(*bounds);

    const auto allowCompact =
      map.selection().allBrushes().size()
      > static_cast<size_t>(pref(Preferences::PictureDragThreshold));
    const auto busy = MapDocument::ScopedBusy{m_document, allowCompact};
    rotateSelection(map, center, axis, angle, allowCompact);
  }
  else if (!map.selection().hasNodes() && map.selection().hasBrushFaces())
  {
    const auto axis = rotationAxis(axisSpec, clockwise);
    const auto angle = vm::Cd::half_pi();

    auto sum = vm::vec3d{0, 0, 0};
    for (const auto& faceHandle : map.selection().brushFaces)
    {
      sum = sum + faceHandle.face().center();
    }
    const auto center =
      sum / static_cast<double>(map.selection().brushFaces.size());
    mdl::rotateSelectedNodes(map, center, axis, angle, false);
  }
}

vm::vec3d MapViewBase::rotationAxis(
  const vm::rotation_axis axisSpec, const bool clockwise) const
{
  vm::vec3d axis;
  switch (axisSpec)
  {
  case vm::rotation_axis::roll:
    axis = -moveDirection(vm::direction::forward);
    break;
  case vm::rotation_axis::pitch:
    axis = moveDirection(vm::direction::right);
    break;
  case vm::rotation_axis::yaw:
    axis = moveDirection(vm::direction::up);
    break;
    switchDefault();
  }

  return clockwise ? -axis : axis;
}

void MapViewBase::decreaseSculptSize()
{
  m_toolBox.sculptPaintTool().decreaseSize();
  update();
}

void MapViewBase::increaseSculptSize()
{
  m_toolBox.sculptPaintTool().increaseSize();
  update();
}

void MapViewBase::cycleSculptShape()
{
  m_toolBox.sculptPaintTool().cycleShape();
  update();
}

void MapViewBase::flip(const vm::direction direction)
{
  if (
    !m_toolBox.dragging() && m_toolBox.clipToolActive()
    && m_toolBox.clipTool().hasPendingSelectionSwap())
  {
    m_toolBox.clipTool().flushPendingSelectionSwap();
  }

  if (canFlip())
  {
    const auto nudge = MapDocument::ScopedNudgeCommand{m_document};

    auto& map = m_document.map();

    // If we snap the selection bounds' center to the grid size, then
    // selections that are an odd number of grid units wide get translated.
    // Instead, snap to 1/2 the grid size.
    // (see: https://github.com/TrenchBroom/TrenchBroom/issues/1495 )
    auto halfGrid = mdl::Grid{map.grid().size()};
    halfGrid.decSize();

    const auto center = halfGrid.referencePoint(*map.selectionBounds());
    const auto axis = flipAxis(direction);

    const auto allowCompact =
      map.selection().allBrushes().size()
      > static_cast<size_t>(pref(Preferences::PictureDragThreshold));
    const auto busy = MapDocument::ScopedBusy{m_document, allowCompact};
    flipSelection(map, center, axis, allowCompact);
  }
}

bool MapViewBase::canFlip() const
{
  const auto& map = m_document.map();
  return !m_toolBox.dragging() && !m_toolBox.anyNodeHandleToolActive()
         && map.selection().hasNodes();
}

void MapViewBase::moveUv(const vm::direction direction, const UvActionMode mode)
{
  auto& map = m_document.map();
  const auto offset = moveUvOffset(direction, mode);
  applySurfaceUvAction(
    map,
    "Translate UV",
    map.selection().hasBrushFaces(),
    [&]() { translateUv(map, camera().up(), camera().right(), offset); },
    [&]() { mdl::translatePatchUv(map, camera().up(), camera().right(), offset); });
}

vm::vec2f MapViewBase::moveUvOffset(
  const vm::direction direction, const UvActionMode mode) const
{
  switch (direction)
  {
  case vm::direction::up:
    return vm::vec2f{0.0f, moveUvDistance(mode)};
  case vm::direction::down:
    return vm::vec2f{0.0f, -moveUvDistance(mode)};
  case vm::direction::left:
    return vm::vec2f{-moveUvDistance(mode), 0.0f};
  case vm::direction::right:
    return vm::vec2f{moveUvDistance(mode), 0.0f};
  case vm::direction::forward:
  case vm::direction::backward:
    return vm::vec2f{};
    switchDefault();
  }
}

float MapViewBase::moveUvDistance(const UvActionMode mode) const
{
  const auto& map = m_document.map();
  const auto& grid = map.grid();
  const auto gridSize = static_cast<float>(grid.actualSize());

  switch (mode)
  {
  case UvActionMode::Fine:
    return 1.0f;
  case UvActionMode::Coarse:
    return 2.0f * gridSize;
  case UvActionMode::Normal:
    return gridSize;
    switchDefault();
  }
}

void MapViewBase::rotateUv(const bool clockwise, const UvActionMode mode)
{
  auto& map = m_document.map();
  const auto angle = rotateUvAngle(clockwise, mode);
  applySurfaceUvAction(
    map,
    "Rotate UV",
    map.selection().hasBrushFaces(),
    [&]() { mdl::rotateUv(map, angle); },
    [&]() { mdl::rotatePatchUv(map, angle); });
}

float MapViewBase::rotateUvAngle(const bool clockwise, const UvActionMode mode) const
{
  const auto& map = m_document.map();
  const auto& grid = map.grid();
  const auto gridAngle = static_cast<float>(vm::to_degrees(grid.angle()));
  auto angle = 0.0f;

  switch (mode)
  {
  case UvActionMode::Fine:
    angle = 1.0f;
    break;
  case UvActionMode::Coarse:
    angle = 90.0f;
    break;
  case UvActionMode::Normal:
    angle = gridAngle;
    break;
  }
  return clockwise ? angle : -angle;
}

void MapViewBase::flipUv(const vm::direction direction)
{
  auto& map = m_document.map();
  const bool isHFlip =
    (direction == vm::direction::left || direction == vm::direction::right);
  applySurfaceUvAction(
    map,
    isHFlip ? "Flip UV Horizontally" : "Flip UV Vertically",
    map.selection().hasBrushFaces(),
    [&]() { mdl::flipUv(map, camera().up(), camera().right(), direction); },
    [&]() { mdl::flipPatchUvCameraRelative(map, camera().up(), camera().right(), direction); });
}

void MapViewBase::resetUv()
{
  auto& map = m_document.map();
  applySurfaceUvAction(
    map,
    "Reset UV",
    map.selection().hasAnyBrushFaces(),
    [&]() {
      setBrushFaceAttributes(
        map,
        mdl::resetAll(map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes));
    },
    [&]() { mdl::resetPatchUv(map); });
}

void MapViewBase::resetUvToWorld()
{
  auto& map = m_document.map();
  applySurfaceUvAction(
    map,
    "Reset UV to World",
    map.selection().hasAnyBrushFaces(),
    [&]() {
      setBrushFaceAttributes(
        map,
        mdl::resetAllToParaxial(
          map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes));
    },
    [&]() { mdl::resetPatchUvToWorld(map); });
}

void MapViewBase::assembleBrush()
{
  if (m_toolBox.assembleBrushToolActive())
  {
    m_toolBox.performAssembleBrush();
  }
}

void MapViewBase::assemblePatch()
{
  if (m_toolBox.assemblePatchToolActive())
  {
    m_toolBox.performAssemblePatch();
  }
}

void MapViewBase::performCurveShape()
{
  if (m_toolBox.curveShapeToolActive())
  {
    m_toolBox.performCurveShape();
  }
}

void MapViewBase::drawShape()
{
  if (m_toolBox.drawShapeTool().active() && m_toolBox.drawShapeTool().hasPendingShapeVolume())
  {
    m_toolBox.performDrawShape();
  }
}

void MapViewBase::toggleClipSide()
{
  m_toolBox.toggleClipSide();
}

void MapViewBase::performClip()
{
  m_toolBox.performClip();
}

void MapViewBase::removeLastClipPoint()
{
  m_toolBox.removeLastClipPoint();
}

void MapViewBase::performBoolean()
{
  m_toolBox.performBoolean();
}

void MapViewBase::performTwist()
{
  m_toolBox.performTwist();
}

void MapViewBase::resetCameraZoom()
{
  camera().setZoom(1.0f);
}

void MapViewBase::cancel()
{
  if (!ToolBoxConnector::cancel())
  {
    auto& map = m_document.map();
    if (
      m_toolBox.defaultToolMode() == DefaultToolMode::DrawShape && !m_toolBox.dragging())
    {
      m_toolBox.setDefaultToolMode(DefaultToolMode::Select);
    }
    else if (map.selection().hasAny())
    {
      deselectAll(map);
    }
    else if (map.editorContext().currentGroup())
    {
      closeGroup(map);
    }
  }
}

void MapViewBase::deactivateCurrentTool()
{
  m_toolBox.deactivateAllTools();
  if (!m_toolBox.dragging())
  {
    m_toolBox.setDefaultToolMode(DefaultToolMode::Select);
  }
}

void MapViewBase::createPointEntity()
{
  auto* action = qobject_cast<const QAction*>(sender());
  if (!action)
  {
    return;
  }
  auto& map = m_document.map();

  const auto classname = action->data().toString().toStdString();
  if (const auto* definition = map.entityDefinitionManager().definition(classname))
  {
    if (
      mdl::getType(*definition) == mdl::EntityDefinitionType::Point
      && definition->pointEntityDefinition)
    {
      createPointEntity(*definition);
    }
  }
  else
  {
    map.logger().error() << "Unknown entity classname: " << classname;
  }
}

void MapViewBase::createBrushEntity()
{
  auto* action = qobject_cast<const QAction*>(sender());
  if (!action)
  {
    return;
  }
  auto& map = m_document.map();

  const auto classname = action->data().toString().toStdString();
  if (const auto* definition = map.entityDefinitionManager().definition(classname))
  {
    createBrushEntity(*definition);
  }
  else
  {
    map.logger().error() << "Unknown entity classname: " << classname;
  }
}

void MapViewBase::createPointEntity(const mdl::EntityDefinition& definition)
{
  contract_pre(definition.pointEntityDefinition);

  auto& map = m_document.map();
  const auto delta = computePointEntityPosition(definition.pointEntityDefinition->bounds);
  mdl::createPointEntity(map, definition, delta);
}

void MapViewBase::createBrushEntity(const mdl::EntityDefinition& definition)
{
  if (
    !canCreateBrushEntity()
    || mdl::getType(definition) != mdl::EntityDefinitionType::Brush)
  {
    return;
  }
  auto& map = m_document.map();
  mdl::createBrushEntity(map, definition);
}

bool MapViewBase::canCreateBrushEntity()
{
  const auto& map = m_document.map();
  return map.editorContext().canChangeSelection()
         && map.selection().hasOnlyGeometryNodes();
}

void MapViewBase::toggleTagVisible(const mdl::SmartTag& tag)
{
  const auto tagIndex = tag.index();

  auto& map = m_document.map();
  auto& editorContext = map.editorContext();
  auto hiddenTags = editorContext.hiddenTags();
  hiddenTags ^= mdl::TagType::Type{1} << tagIndex;
  editorContext.setHiddenTags(hiddenTags);
}

void MapViewBase::enableTag(const mdl::SmartTag& tag)
{
  contract_pre(tag.canEnable());

  auto& map = m_document.map();
  auto transaction = mdl::Transaction{map, "Turn Selection into " + tag.name()};
  auto callback = EnableDisableTagCallback{};
  tag.enable(callback, map);
  transaction.commit();
}

void MapViewBase::disableTag(const mdl::SmartTag& tag)
{
  contract_pre(tag.canDisable());

  auto& map = m_document.map();
  auto transaction = mdl::Transaction{map, "Turn Selection into non-" + tag.name()};
  auto callback = EnableDisableTagCallback{};
  tag.disable(callback, map);
  transaction.commit();
}

void MapViewBase::makeSelectionStructural()
{
  auto& map = m_document.map();
  auto callback = EnableDisableTagCallback{};
  mdl::makeStructural(map, map.selection().nodes, callback);
}

void MapViewBase::moveSelectedNodesToEntity()
{
  auto& map = m_document.map();
  const auto nodes = map.selection().nodes;
  if (nodes.empty() || !map.selection().hasOnlyGeometryNodes())
  {
    return;
  }
  auto& newParent = findNewParentEntityForNodes(nodes);
  if (
    dynamic_cast<const mdl::EntityNode*>(&newParent) == nullptr
    || !canReparentNodes(nodes, &newParent))
  {
    return;
  }

  mdl::moveToEntity(map, nodes, newParent);
}

void MapViewBase::toggleEntityDefinitionVisible(const mdl::EntityDefinition& definition)
{
  auto& map = m_document.map();

  auto& editorContext = map.editorContext();
  editorContext.setEntityDefinitionHidden(
    definition, !editorContext.entityDefinitionHidden(definition));
}

void MapViewBase::createEntity(const mdl::EntityDefinition& definition)
{
  switch (getType(definition))
  {
  case mdl::EntityDefinitionType::Point:
    createPointEntity(definition);
    break;
  case mdl::EntityDefinitionType::Brush:
    if (canCreateBrushEntity())
    {
      createBrushEntity(definition);
    }
    break;
    switchDefault();
  }
}

void MapViewBase::toggleShowEntityClassnames()
{
  togglePref(Preferences::ShowEntityClassnames);
}

void MapViewBase::toggleShowGroupBounds()
{
  togglePref(Preferences::ShowGroupBounds);
}

void MapViewBase::toggleShowBrushEntityBounds()
{
  togglePref(Preferences::ShowBrushEntityBounds);
}

void MapViewBase::toggleShowPointEntityBounds()
{
  togglePref(Preferences::ShowPointEntityBounds);
}

void MapViewBase::toggleShowPointEntities()
{
  togglePref(Preferences::ShowPointEntities);
}

void MapViewBase::toggleShowPointEntityModels()
{
  togglePref(Preferences::ShowPointEntityModels);
}

void MapViewBase::toggleShowBrushes()
{
  togglePref(Preferences::ShowBrushes);
}

void MapViewBase::showMaterials()
{
  setPref(Preferences::FaceRenderMode, Preferences::FaceRenderModeTextured);
}

void MapViewBase::hideMaterials()
{
  setPref(Preferences::FaceRenderMode, Preferences::FaceRenderModeFlat);
}

void MapViewBase::hideFaces()
{
  setPref(Preferences::FaceRenderMode, Preferences::FaceRenderModeSkip);
}

void MapViewBase::toggleShadeFaces()
{
  togglePref(Preferences::ShadeFaces);
}

void MapViewBase::toggleShowFog()
{
  togglePref(Preferences::ShowFog);
}

void MapViewBase::toggleShowEdges()
{
  togglePref(Preferences::ShowEdges);
}

void MapViewBase::toggleShowPatchCollision()
{
  togglePref(Preferences::ShowPatchCollision);
}

void MapViewBase::showAllEntityLinks()
{
  setPref(Preferences::FaceRenderMode, Preferences::EntityLinkModeAll);
}

void MapViewBase::showTransitivelySelectedEntityLinks()
{
  setPref(Preferences::FaceRenderMode, Preferences::EntityLinkModeTransitive);
}

void MapViewBase::showDirectlySelectedEntityLinks()
{
  setPref(Preferences::FaceRenderMode, Preferences::EntityLinkModeDirect);
}

void MapViewBase::hideAllEntityLinks()
{
  setPref(Preferences::FaceRenderMode, Preferences::EntityLinkModeNone);
}

void MapViewBase::setShowLightVolumes(const std::string& visibility)
{
  contract_pre(
    visibility == Preferences::ShowLightVolumesOff
    || visibility == Preferences::ShowLightVolumesSelected
    || visibility == Preferences::ShowLightVolumesAll);

  setPref(Preferences::ShowLightVolumes, visibility);
}

bool MapViewBase::event(QEvent* event)
{
  if (event->type() == QEvent::WindowDeactivate)
  {
    cancelMouseDrag();
  }

  return RenderView::event(event);
}

void MapViewBase::focusInEvent(QFocusEvent* event)
{
  updateActionStates(); // enable/disable QShortcut's to reflect whether we have focus
                        // (needed because of QOpenGLWindow; see comment in
                        // createAndRegisterShortcut)
  updateModifierKeys();
  update();
  RenderView::focusInEvent(event);
}

void MapViewBase::focusOutEvent(QFocusEvent* event)
{
  clearModifierKeys();
  update();
  RenderView::focusOutEvent(event);
}

ActionContext::Type MapViewBase::actionContext() const
{
  const auto& map = m_document.map();

  const auto viewContext = viewActionContext();
  auto toolContext =
    m_toolBox.assembleBrushToolActive()  ? ActionContext::AssembleBrushTool
    : m_toolBox.assemblePatchToolActive() ? ActionContext::AssemblePatchTool
    : m_toolBox.curveShapeToolActive()   ? ActionContext::CurveShapeTool
    : m_toolBox.clipToolActive()         ? ActionContext::ClipTool
    : m_toolBox.anyVertexToolActive()    ? ActionContext::AnyVertexTool
    : m_toolBox.controlPointToolActive() ? ActionContext::ControlPointTool
    : m_toolBox.rotateToolActive()       ? ActionContext::RotateTool
    : m_toolBox.sweepToolActive()        ? ActionContext::SweepTool
    : m_toolBox.scaleToolActive()        ? ActionContext::ScaleTool
    : m_toolBox.shearToolActive()        ? ActionContext::ShearTool
    : m_toolBox.bevelToolActive()        ? ActionContext::BevelTool
    : m_toolBox.twistToolActive()        ? ActionContext::TwistTool
    : m_toolBox.bendToolActive()         ? ActionContext::BendTool
    : m_toolBox.anyBooleanToolActive()   ? ActionContext::BooleanTool
    : m_toolBox.sculptPaintToolActive()  ? ActionContext::SculptPaintTool
    : m_toolBox.modalExtrudeToolActive() ? ActionContext::ModalExtrudeTool
                                         : ActionContext::NoTool;
  if (m_toolBox.rotateToolActive())
  {
    toolContext |= ActionContext::RotateTool;
  }
  if (m_toolBox.scaleToolActive())
  {
    toolContext |= ActionContext::ScaleTool;
  }
  if (m_toolBox.shearToolActive())
  {
    toolContext |= ActionContext::ShearTool;
  }
  const auto selectionContext =
    m_toolBox.selectionOwnedByTool()  ? ActionContext::SelectionOwnedByTool
    : map.selection().hasNodes()      ? ActionContext::NodeSelection
    : map.selection().hasAnyFaces()   ? ActionContext::FaceSelection
                                      : ActionContext::NoSelection;
  return viewContext | toolContext | selectionContext;
}

void MapViewBase::installActivationTracker(MapViewActivationTracker& activationTracker)
{
  activationTracker.addWindow(this);
}

bool MapViewBase::isCurrent() const
{
  return m_isCurrent;
}

MapViewBase* MapViewBase::firstMapViewBase()
{
  return this;
}

bool MapViewBase::cancelMouseDrag()
{
  return ToolBoxConnector::cancelDrag();
}

void MapViewBase::flashSelection()
{
  auto animation =
    std::make_unique<FlashSelectionAnimation>(m_document.mapRenderer(), this, 300);
  m_animationManager->runAnimation(std::move(animation), true);
}

void MapViewBase::refreshViews()
{
  if (!isProcessingInput())
  {
    update();
  }
}

void MapViewBase::initializeGL()
{
  if (doInitializeGL())
  {
    const auto& glInfo = m_appController.glManager().glInfo();

    auto& logger = m_document.logger();
    logger.info() << "Renderer info: " << glInfo.renderer << " version " << glInfo.version
                  << " from " << glInfo.vendor;
    logger.info() << "Depth buffer bits: " << depthBits();
    logger.info() << "Multisampling "
                  << kdl::str_select(multisample(), "enabled", "disabled");
  }
}

bool MapViewBase::shouldRenderFocusIndicator() const
{
  return true;
}

void MapViewBase::renderContents(gl::Gl& gl)
{
  preRender();

  const auto& fontPath = pref(Preferences::RendererFontPath);
  const auto fontSize = static_cast<size_t>(pref(Preferences::RendererFontSize));
  const auto fontDescriptor = gl::FontDescriptor{fontPath, fontSize};

  const auto& map = m_document.map();
  const auto& grid = map.grid();

  auto renderContext =
    render::RenderContext{gl, renderMode(), camera(), fontManager(), shaderManager()};
  renderContext.setFilterMode(
    pref(Preferences::TextureMinFilter), pref(Preferences::TextureMagFilter));
  renderContext.setShowMaterials(
    pref(Preferences::FaceRenderMode) == Preferences::FaceRenderModeTextured);
  renderContext.setShowFaces(
    pref(Preferences::FaceRenderMode) != Preferences::FaceRenderModeSkip);
  renderContext.setShowEdges(pref(Preferences::ShowEdges));
  renderContext.setShadeFaces(pref(Preferences::ShadeFaces));
  renderContext.setShowPointEntities(pref(Preferences::ShowPointEntities));
  renderContext.setShowPointEntityModels(pref(Preferences::ShowPointEntityModels));
  renderContext.setShowEntityClassnames(pref(Preferences::ShowEntityClassnames));
  renderContext.setShowGroupBounds(pref(Preferences::ShowGroupBounds));
  renderContext.setShowBrushEntityBounds(pref(Preferences::ShowBrushEntityBounds));
  renderContext.setShowPointEntityBounds(pref(Preferences::ShowPointEntityBounds));
  renderContext.setShowFog(pref(Preferences::ShowFog));
  renderContext.setShowGrid(grid.visible());
  renderContext.setGridSize(grid.actualSize());
  renderContext.setDpiScale(static_cast<float>(window()->devicePixelRatioF()));
  renderContext.setSoftMapBounds(
    pref(Preferences::ShowSoftMapBounds)
      ? vm::bbox3f{softMapBounds(map).bounds.value_or(vm::bbox3d{})}
      : vm::bbox3f{});

  setupGL(renderContext);
  setRenderOptions(renderContext);

  auto renderBatch = render::RenderBatch{vboManager()};

  renderGrid(renderContext, renderBatch);
  renderMap(m_document.mapRenderer(), renderContext, renderBatch);
  // before the tools, so that the control point handles stay on top of the collision edges
  renderPatchCollision(renderContext, renderBatch);
  renderTools(m_toolBox, renderContext, renderBatch);

  renderCoordinateSystem(renderContext, renderBatch);
  renderSoftWorldBounds(renderContext, renderBatch);
  renderPointFile(renderContext, renderBatch);
  renderPortalFile(renderContext, renderBatch);
  renderAasOverlay(renderContext, renderBatch);
  renderCompass(renderBatch);
  renderFPS(renderContext, renderBatch);
  renderViewportStats(renderContext, renderBatch);

  renderBatch.render(renderContext);
}

void MapViewBase::preRender() {}

void MapViewBase::renderGrid(render::RenderContext&, render::RenderBatch&) {}

void MapViewBase::setupGL(render::RenderContext& context)
{
  auto& gl = context.gl();

  const auto widgetWidth = width();
  const auto widgetHeight = height();
  if (widgetWidth > 0 && widgetHeight > 0)
  {
    const auto expectedViewport = gl::Camera::Viewport{0, 0, widgetWidth, widgetHeight};
    if (camera().viewport() != expectedViewport)
    {
      camera().setViewport(expectedViewport);
    }
  }

  const auto& viewport = context.camera().viewport();
  const auto r = devicePixelRatioF();
  const auto x = static_cast<int>(std::lround(viewport.x * r));
  const auto y = static_cast<int>(std::lround(viewport.y * r));
  const auto vpWidth = static_cast<int>(std::lround(viewport.width * r));
  const auto vpHeight = static_cast<int>(std::lround(viewport.height * r));
  gl.viewport(x, y, vpWidth, vpHeight);

  if (pref(Preferences::EnableMSAA))
  {
    gl.enable(GL_MULTISAMPLE);
  }
  else
  {
    gl.disable(GL_MULTISAMPLE);
  }
  gl.enable(GL_BLEND);
  gl.blendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  gl.shadeModel(GL_SMOOTH);
}

void MapViewBase::renderCoordinateSystem(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch)
{
  if (pref(Preferences::ShowAxes))
  {
    const auto& map = m_document.map();
    const auto& worldBounds = map.worldBounds();

    auto renderService = render::RenderService{renderContext, renderBatch};
    renderService.renderCoordinateSystem(vm::bbox3f{worldBounds});
  }
}

void MapViewBase::renderSoftWorldBounds(render::RenderContext&, render::RenderBatch&) {}

void MapViewBase::renderPointFile(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch)
{
  if (const auto* pointFile = m_document.pointTrace())
  {
    auto renderService = render::RenderService{renderContext, renderBatch};
    renderService.setForegroundColor(pref(Preferences::PointFileColor));
    renderService.renderLineStrip(pointFile->points());
  }
}

void MapViewBase::renderPortalFile(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch)
{
  if (!m_portalFileRenderer)
  {
    validatePortalFileRenderer(renderContext);
    contract_assert(m_portalFileRenderer);
  }
  renderBatch.add(m_portalFileRenderer.get());
}

void MapViewBase::invalidatePortalFileRenderer()
{
  m_portalFileRenderer = nullptr;
}

void MapViewBase::renderAasOverlay(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch)
{
  // Phase 2C K5: no overlay loaded, no renderer and no cost
  if (auto* renderer = m_document.aasOverlayRenderer())
  {
    renderer->render(renderContext, renderBatch);
  }
}

void MapViewBase::renderPatchCollision(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch)
{
  // the 3D view only: the 2D views would each compute and keep every patch again, and a
  // wireframe of the collision over their own wireframe says little. Only for a map format
  // that keeps a patch's subdivisions, whose game this collision is
  const auto& map = m_document.map();
  if (
    !renderContext.render3D() || !pref(Preferences::ShowPatchCollision)
    || !patchCollisionAvailable()
    || !mdl::hasPatchSubdivisionSupport(map.worldNode().mapFormat()))
  {
    m_patchCollisionCache.clear();
    return;
  }

  const auto& patches = map.selection().allPatches();
  m_patchCollisionCache.keepOnly(patches);
  if (patches.empty())
  {
    return;
  }

  // a frame computes at most this many patches anew. Past that a patch draws the edges it
  // had (a drag of very many patches lags instead of losing its edges), and the next
  // frame starts with the first patch this one skipped, so that every patch gets its turn
  constexpr size_t MaxComputesPerFrame = 256u;
  const auto patchCount = patches.size();
  const auto start = m_patchCollisionCursor < patchCount ? m_patchCollisionCursor : 0u;
  auto computed = size_t(0);
  auto firstSkipped = patchCount;

  // one batch of lines a frame, whatever the number of selected patches
  auto allEdges = std::vector<vm::vec3f>{};
  allEdges.reserve(m_patchCollisionPointCount);
  for (auto n = size_t(0); n < patchCount; ++n)
  {
    const auto index = (start + n) % patchCount;
    const auto& patchNode = *patches[index];
    const auto* patchEdges = m_patchCollisionCache.findEdges(patchNode);
    if (!patchEdges)
    {
      if (computed < MaxComputesPerFrame)
      {
        ++computed;
        patchEdges = &m_patchCollisionCache.edges(patchNode);
      }
      else
      {
        if (firstSkipped == patchCount)
        {
          firstSkipped = index;
        }
        patchEdges = m_patchCollisionCache.findStaleEdges(patchNode);
      }
    }

    if (patchEdges)
    {
      allEdges.insert(allEdges.end(), patchEdges->begin(), patchEdges->end());
    }
  }
  m_patchCollisionCursor = firstSkipped < patchCount ? firstSkipped : 0u;
  m_patchCollisionPointCount = allEdges.size();

  if (!allEdges.empty())
  {
    // a picture-only drag of a large selection moves no node until the release: the edges
    // follow the preview as the selection's picture does
    if (const auto& preview = map.dragPreviewTransform())
    {
      const auto transform = vm::mat4x4f{*preview};
      for (auto& point : allEdges)
      {
        point = transform * point;
      }
    }

    // the collision surface is coarser than the drawn one, so on the outside of a curve its
    // edges lie behind the drawn patch: occluded parts are shown dimmed, not hidden
    auto renderService = render::RenderService{renderContext, renderBatch};
    renderService.setShowOccludedObjectsTransparent();
    renderService.setForegroundColor(pref(Preferences::PatchCollisionColor));
    renderService.setLineWidth(2.0f);
    renderService.renderLines(allEdges);
  }

  if (firstSkipped < patchCount)
  {
    update();
  }
}

void MapViewBase::moveCameraToShowPlace(const vm::vec3f& place, float)
{
  moveCameraToPosition(place, true);
}

void MapViewBase::renderLightVolumeFills(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch)
{
  // both views enqueue the fills first, so the volumes are collected here once per frame
  collectLightVolumes(renderContext);
  m_lightVolumeRenderer->addFills(renderBatch);
}

void MapViewBase::renderLightVolumeLines(
  render::RenderContext&, render::RenderBatch& renderBatch)
{
  // the lines share the arrays that renderLightVolumeFills collected for this frame
  m_lightVolumeRenderer->addLines(renderBatch);
}

void MapViewBase::collectLightVolumes(render::RenderContext& renderContext)
{
  // the preferences are read once per frame, never per light; the renderer rebuilds only
  // what is dirty and draws nothing unless the game config sets entities.lightEditor
  const auto style = render::LightVolumeStyle{
    std::clamp(double(pref(Preferences::LightVolumeAlpha)), 0.0, 1.0),
    std::clamp(pref(Preferences::LightVolumeShells), 2, 8),
    renderContext.render2D(),
    false,
  };
  m_lightVolumeRenderer->collect(m_document.map(), lightVolumeVisibility(), style);
}

void MapViewBase::validatePortalFileRenderer(render::RenderContext&)
{
  contract_pre(m_portalFileRenderer == nullptr);

  m_portalFileRenderer = std::make_unique<render::PrimitiveRenderer>();

  if (const auto* portals = m_document.portals())
  {
    for (const auto& portal : *portals)
    {
      m_portalFileRenderer->renderFilledPolygon(
        pref(Preferences::PortalFileFillColor),
        render::PrimitiveRendererOcclusionPolicy::Hide,
        render::PrimitiveRendererCullingPolicy::ShowBackfaces,
        portal.vertices());

      const auto lineWidth = 4.0f;
      m_portalFileRenderer->renderPolygon(
        pref(Preferences::PortalFileBorderColor),
        lineWidth,
        render::PrimitiveRendererOcclusionPolicy::Hide,
        portal.vertices());
    }
  }
}

void MapViewBase::renderCompass(render::RenderBatch& renderBatch)
{
  if (m_compass)
  {
    m_compass->render(renderBatch);
  }
}

void MapViewBase::renderFPS(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch)
{
  if (pref(Preferences::ShowFPS))
  {
    auto renderService = render::RenderService{renderContext, renderBatch};
    renderService.renderHeadsUp(m_currentFPS);
  }
}

void MapViewBase::renderViewportStats(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch)
{
  if (!pref(Preferences::ShowViewportStats))
  {
    return;
  }

  const auto& worldNode = m_document.map().worldNode();
  const auto brushes = worldNode.structuralBrushCount();
  const auto maxBrushes = std::max(1, pref(Preferences::MaxStructuralBrushes));

  const auto entities = worldNode.entityCount();
  const auto maxEntities = std::max(1, pref(Preferences::MaxEntities));

  const auto memSample = sampleEditorMemoryThrottled();
  const auto maxMemMb = pref(Preferences::MaxEditorMemoryMB);
  const auto maxMemBytes = maxMemMb > 0
                             ? static_cast<uint64_t>(maxMemMb) * 1024u * 1024u
                             : memSample.systemRamBytes;

  auto stats = gl::AttrString{};
  stats.appendLeftJustified(fmt::format("Brushes: {}/{}", brushes, maxBrushes));
  stats.appendLeftJustified(fmt::format("Entities: {}/{}", entities, maxEntities));
  stats.appendLeftJustified(
    fmt::format("Memory: {}", formatMemoryCounter(memSample.processBytes, maxMemBytes)));

  auto renderService = render::RenderService{renderContext, renderBatch};
  // Offset past the bottom-left compass widget ([10..100, 10..100]) at 50% opacity.
  renderService.renderBottomLeftOverlay(stats, 108.0f, 12.0f, 0.5f);
}

void MapViewBase::processEvent(const KeyEvent& event)
{
  ToolBoxConnector::processEvent(event);
}

void MapViewBase::processEvent(const MouseEvent& event)
{
  ToolBoxConnector::processEvent(event);
}

void MapViewBase::processEvent(const ScrollEvent& event)
{
  ToolBoxConnector::processEvent(event);
}

void MapViewBase::processEvent(const GestureEvent& event)
{
  ToolBoxConnector::processEvent(event);
}

void MapViewBase::processEvent(const CancelEvent& event)
{
  ToolBoxConnector::processEvent(event);
}

struct MapViewBase::PopupMenuState
{
  bool initialized = false;
  bool nodesValid = true;
  mdl::Node* clickedTarget = nullptr;
  bool clickedSelectable = false;
  bool clickedIsBrush = false;
  bool clickedIsPatch = false;
  bool clickedIsGeometry = false;
  NotifierConnection validityConn;

  static bool isToolImposedSelectionBlock(const MapViewToolBox& toolBox)
  {
    return toolBox.curveShapeToolActive()
           || (toolBox.assembleBrushToolActive()
               && !toolBox.assembleBrushTool().shapeKind().has_value())
           || (toolBox.assemblePatchToolActive()
               && toolBox.assemblePatchTool().shapeKind() == PatchShapeKind::Freeform);
  }

  static bool ensureClickedNodeSelected(
    const QPointer<MapViewBase>& self, const std::shared_ptr<PopupMenuState>& state)
  {
    if (
      !self || !state || !state->nodesValid || !state->clickedTarget
      || !state->clickedSelectable)
    {
      return false;
    }
    if (state->clickedTarget->selected())
    {
      return false;
    }
    auto& curMap = self->m_document.map();
    if (
      !curMap.editorContext().canChangeSelection()
      || !curMap.editorContext().selectable(*state->clickedTarget))
    {
      return false;
    }
    auto transaction = mdl::Transaction{curMap, "Select Object"};
    mdl::deselectAll(curMap);
    mdl::selectNodes(curMap, {state->clickedTarget});
    transaction.commit();
    return true;
  }

  template <typename CanToggleFn, typename IsActiveFn, typename ToggleFn>
  static void activateToolWithAutoSelect(
    const QPointer<MapViewBase>& self,
    const std::shared_ptr<PopupMenuState>& state,
    CanToggleFn&& canToggleFn,
    IsActiveFn&& isActiveFn,
    ToggleFn&& toggleFn,
    const bool autoSelectClicked = true)
  {
    if (!self)
    {
      return;
    }
    const bool toolBlockedSelection = isToolImposedSelectionBlock(self->m_toolBox);
    if (toolBlockedSelection)
    {
      // Switching out of a tool that imposes blockSelection (e.g. Curve / Freeform):
      // arm the target tool first so blockSelection clears, then auto-select the clicked node.
      if (!isActiveFn(*self) && canToggleFn(*self))
      {
        toggleFn(*self);
      }
      if (autoSelectClicked)
      {
        ensureClickedNodeSelected(self, state);
      }
      return;
    }

    if (autoSelectClicked)
    {
      ensureClickedNodeSelected(self, state);
    }
    if (!isActiveFn(*self) && canToggleFn(*self))
    {
      toggleFn(*self);
    }
  }

  static void activateBrushShape(
    const QPointer<MapViewBase>& self,
    const std::shared_ptr<PopupMenuState>& /*state*/,
    const std::optional<DrawShapeToolExtensionKind> kind)
  {
    if (!self)
    {
      return;
    }
    self->m_toolBox.assembleBrushTool().setShapeKind(kind);
    self->m_toolBox.activateAssembleBrushTool();
  }

  static bool isValidLayer(const mdl::Map& map, const mdl::LayerNode* layerNode)
  {
    if (!layerNode)
    {
      return false;
    }
    const auto allLayers = map.worldNode().allLayers();
    return std::ranges::any_of(
      allLayers, [layerNode](const mdl::LayerNode* candidate) { return candidate == layerNode; });
  }

  static std::vector<mdl::LayerNode*> filterValidLayers(
    const mdl::Map& map, const std::vector<mdl::LayerNode*>& layers)
  {
    const auto allLayers = map.worldNode().allLayers();
    auto valid = std::vector<mdl::LayerNode*>{};
    valid.reserve(layers.size());
    for (auto* layer : layers)
    {
      if (
        layer
        && std::ranges::any_of(
          allLayers,
          [layer](const mdl::LayerNode* candidate) { return candidate == layer; }))
      {
        valid.push_back(layer);
      }
    }
    return valid;
  }
};

void MapViewBase::doShowPopupMenu()
{
  if (m_popupMenuOpen || m_popupMenuPending)
  {
    return;
  }

  m_popupMenuPending = true;
  // We process input events during paint event processing, but we cannot show a popup
  // menu during paint processing, so we enqueue an event for later.
  QMetaObject::invokeMethod(this, "showPopupMenuLater", Qt::QueuedConnection);
}

std::vector<RadialMenuSector> MapViewBase::buildRadialMenuSectorsForTesting(
  const mdl::PickResult* pickResultOverride)
{
  auto state = std::make_shared<PopupMenuState>();
  const auto config = parseRadialMenuConfig(pref(Preferences::RadialMenuConfig));
  return buildRadialMenuSectors(
    config, state, pickResultOverride ? *pickResultOverride : pickResult());
}

std::vector<RadialMenuAction> MapViewBase::buildRadialMenuQuickAccessForTesting(
  const mdl::PickResult* pickResultOverride)
{
  auto state = std::make_shared<PopupMenuState>();
  const auto config = parseRadialMenuConfig(pref(Preferences::RadialMenuConfig));
  return buildRadialMenuQuickAccess(
    config, state, pickResultOverride ? *pickResultOverride : pickResult());
}

void MapViewBase::initPopupMenuState(
  const std::shared_ptr<PopupMenuState>& state,
  const mdl::PickResult& currentPickResult)
{
  if (!state || state->initialized)
  {
    return;
  }
  state->initialized = true;

  const auto weakState = std::weak_ptr<PopupMenuState>{state};
  state->validityConn += m_document.nodesWillBeRemovedNotifier.connect(
    [weakState](const auto&) {
      if (auto locked = weakState.lock())
      {
        locked->nodesValid = false;
        locked->clickedTarget = nullptr;
      }
    });
  state->validityConn += m_document.documentWasLoadedNotifier.connect([weakState]() {
    if (auto locked = weakState.lock())
    {
      locked->nodesValid = false;
      locked->clickedTarget = nullptr;
    }
  });

  const auto& map = m_document.map();
  using namespace mdl::HitFilters;

  auto* hitNode = mdl::hitToNode(currentPickResult.first(type(mdl::nodeHitType())));
  auto* clickedGroup = hitNode ? mdl::findOutermostClosedGroup(hitNode) : nullptr;
  mdl::Node* clickedTarget =
    clickedGroup ? static_cast<mdl::Node*>(clickedGroup) : hitNode;
  const bool canChangeOrToolBlocked =
    map.editorContext().canChangeSelection()
    || PopupMenuState::isToolImposedSelectionBlock(m_toolBox);
  const bool clickedSelectable =
    clickedTarget && canChangeOrToolBlocked
    && map.editorContext().selectable(*clickedTarget);
  const bool clickedIsBrush =
    clickedSelectable && dynamic_cast<mdl::BrushNode*>(clickedTarget) != nullptr;
  const bool clickedIsPatch =
    clickedSelectable && dynamic_cast<mdl::PatchNode*>(clickedTarget) != nullptr;
  const bool clickedIsGeometry = clickedIsBrush || clickedIsPatch;

  state->clickedTarget = clickedTarget;
  state->clickedSelectable = clickedSelectable;
  state->clickedIsBrush = clickedIsBrush;
  state->clickedIsPatch = clickedIsPatch;
  state->clickedIsGeometry = clickedIsGeometry;
}

RadialMenuSector MapViewBase::buildRadialSectorForCategory(
  const QString& categoryId,
  const RadialMenuConfigData& config,
  const std::shared_ptr<PopupMenuState>& state,
  const mdl::PickResult& currentPickResult)
{
  initPopupMenuState(state, currentPickResult);

  const auto hasQuickAccessId = [&](const QLatin1StringView id) {
    return std::ranges::find(config.quickAccessIds, id) != config.quickAccessIds.end();
  };

  auto self = QPointer<MapViewBase>{this};
  auto* mapWindow = dynamic_cast<MapWindow*>(window());
  auto win = QPointer<MapWindow>{mapWindow};

  auto& map = m_document.map();
  const auto& nodes = map.selection().nodes;
  const bool clickedIsBrush = state->clickedIsBrush;
  const bool clickedIsPatch = state->clickedIsPatch;
  const bool clickedIsGeometry = state->clickedIsGeometry;

  using namespace mdl::HitFilters;
  auto* hitNode = mdl::hitToNode(currentPickResult.first(type(mdl::nodeHitType())));

  const auto addMainMenuAction =
    [mapWindow, win](
      std::vector<RadialMenuAction>& target,
      const std::filesystem::path& path,
      const QString& labelOverride = {},
      const char* fallbackIconFile = nullptr) {
      if (!mapWindow)
      {
        return;
      }
      auto* qAct = mapWindow->findAction(path);
      if (!qAct)
      {
        return;
      }

      auto item = RadialMenuAction{};
      item.label = labelOverride.isEmpty() ? qAct->text() : labelOverride;
      item.icon =
        !qAct->icon().isNull()
          ? qAct->icon()
          : (fallbackIconFile ? loadSVGIcon(fallbackIconFile) : QIcon{});
      item.enabled = qAct->isEnabled();
      item.checked = qAct->isCheckable() && qAct->isChecked();
      item.callback = [win, path]() {
        if (win)
        {
          if (auto* a = win->findAction(path); a && a->isEnabled())
          {
            a->trigger();
          }
        }
      };
      target.push_back(std::move(item));
    };

  if (categoryId == QStringLiteral("properties"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("Properties");
    sector.icon = loadSVGIcon("EntityInspector.svg");
    sector.enabled = mapWindow != nullptr;
    sector.callback = [self, win, state]() {
      if (!self || !win)
      {
        return;
      }
      PopupMenuState::ensureClickedNodeSelected(self, state);
      win->openEntityProperties();
    };
    return sector;
  }

  if (categoryId == QStringLiteral("geometry"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("Geometry");
    sector.icon = loadSVGIcon("GeometryTools.svg");
    sector.hasActiveTool =
      m_toolBox.anyGeometryToolActive() || m_toolBox.clipToolActive()
      || m_toolBox.rotateToolActive() || m_toolBox.scaleToolActive()
      || m_toolBox.anyVertexToolActive() || m_toolBox.controlPointToolActive()
      || m_toolBox.modalExtrudeToolActive();

    const auto addGeometryTool = [self, state, &sector](
                                   const QString& label,
                                   const char* iconFile,
                                   const bool enabled,
                                   const bool checked,
                                   auto canToggleFn,
                                   auto isActiveFn,
                                   auto toggleFn,
                                   const bool autoSelectClicked = true) {
      auto item = RadialMenuAction{};
      item.label = label;
      item.icon = loadSVGIcon(iconFile);
      item.enabled = enabled;
      item.checked = checked;
      item.callback =
        [self, state, canToggleFn, isActiveFn, toggleFn, autoSelectClicked]() {
          PopupMenuState::activateToolWithAutoSelect(
            self, state, canToggleFn, isActiveFn, toggleFn, autoSelectClicked);
        };
      sector.items.push_back(std::move(item));
    };

    addGeometryTool(
      tr("Shear"),
      "ShearTool.svg",
      m_toolBox.canToggleShearTool() || clickedIsBrush,
      m_toolBox.shearToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleShearTool(); },
      [](MapViewBase& v) { return v.m_toolBox.shearToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleShearTool(); });
    addGeometryTool(
      tr("Sweep"),
      "SweepTool.svg",
      m_toolBox.canToggleSweepTool() || clickedIsBrush,
      m_toolBox.sweepToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleSweepTool(); },
      [](MapViewBase& v) { return v.m_toolBox.sweepToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleSweepTool(); });
    addGeometryTool(
      tr("Bevel"),
      "BevelTool.svg",
      m_toolBox.canToggleBevelTool() || clickedIsBrush,
      m_toolBox.bevelToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleBevelTool(); },
      [](MapViewBase& v) { return v.m_toolBox.bevelToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleBevelTool(); });
    addGeometryTool(
      tr("Twist"),
      "TwistTool.svg",
      m_toolBox.canToggleTwistTool() || clickedIsBrush,
      m_toolBox.twistToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleTwistTool(); },
      [](MapViewBase& v) { return v.m_toolBox.twistToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleTwistTool(); });
    addGeometryTool(
      tr("Bend"),
      "BendTool.svg",
      m_toolBox.canToggleBendTool() || clickedIsBrush,
      m_toolBox.bendToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleBendTool(); },
      [](MapViewBase& v) { return v.m_toolBox.bendToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleBendTool(); });
    addGeometryTool(
      tr("Clip / Inset"),
      "ClipTool.svg",
      m_toolBox.canToggleClipTool() || clickedIsGeometry,
      m_toolBox.clipToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleClipTool(); },
      [](MapViewBase& v) { return v.m_toolBox.clipToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleClipTool(); });
    addGeometryTool(
      tr("Subtract"),
      "BooleanSubtractTool.svg",
      m_toolBox.canToggleBooleanSubtractTool() || clickedIsBrush,
      m_toolBox.booleanSubtractToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleBooleanSubtractTool(); },
      [](MapViewBase& v) { return v.m_toolBox.booleanSubtractToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleBooleanSubtractTool(); });
    addGeometryTool(
      tr("Union"),
      "BooleanUnionTool.svg",
      m_toolBox.canToggleBooleanUnionTool() || clickedIsBrush,
      m_toolBox.booleanUnionToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleBooleanUnionTool(); },
      [](MapViewBase& v) { return v.m_toolBox.booleanUnionToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleBooleanUnionTool(); });
    addGeometryTool(
      tr("Intersect"),
      "BooleanIntersectTool.svg",
      m_toolBox.canToggleBooleanIntersectTool() || clickedIsBrush,
      m_toolBox.booleanIntersectToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleBooleanIntersectTool(); },
      [](MapViewBase& v) { return v.m_toolBox.booleanIntersectToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleBooleanIntersectTool(); });
    addGeometryTool(
      tr("Rotate"),
      "RotateTool.svg",
      m_toolBox.canToggleRotateTool() || clickedIsGeometry,
      m_toolBox.rotateToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleRotateTool(); },
      [](MapViewBase& v) { return v.m_toolBox.rotateToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleRotateTool(); });
    addGeometryTool(
      tr("Scale"),
      "ScaleTool.svg",
      m_toolBox.canToggleScaleTool() || clickedIsGeometry,
      m_toolBox.scaleToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleScaleTool(); },
      [](MapViewBase& v) { return v.m_toolBox.scaleToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleScaleTool(); });

    sector.items.push_back(RadialMenuAction::separator());

    addGeometryTool(
      tr("Vertex"),
      "VertexTool.svg",
      m_toolBox.canToggleAnyVertexTool() || clickedIsBrush,
      m_toolBox.vertexToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleAnyVertexTool(); },
      [](MapViewBase& v) { return v.m_toolBox.vertexToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleVertexTool(); });
    addGeometryTool(
      tr("Edge"),
      "EdgeTool.svg",
      m_toolBox.canToggleAnyVertexTool() || clickedIsBrush,
      m_toolBox.edgeToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleAnyVertexTool(); },
      [](MapViewBase& v) { return v.m_toolBox.edgeToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleEdgeTool(); });
    addGeometryTool(
      tr("Face"),
      "FaceTool.svg",
      m_toolBox.canToggleAnyVertexTool() || clickedIsBrush,
      m_toolBox.faceToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleAnyVertexTool(); },
      [](MapViewBase& v) { return v.m_toolBox.faceToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleFaceTool(); });
    addGeometryTool(
      tr("Control Points"),
      "ControlPointTool.svg",
      m_toolBox.canToggleControlPointTool() || clickedIsPatch,
      m_toolBox.controlPointToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleControlPointTool(); },
      [](MapViewBase& v) { return v.m_toolBox.controlPointToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleControlPointTool(); });
    addGeometryTool(
      tr("Modal Face Extrude"),
      "FaceTool.svg",
      m_toolBox.canToggleModalExtrudeTool() || clickedIsBrush,
      m_toolBox.modalExtrudeToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleModalExtrudeTool(); },
      [](MapViewBase& v) { return v.m_toolBox.modalExtrudeToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleModalExtrudeTool(); });

    sector.items.push_back(RadialMenuAction::separator());

    {
      auto snapItem = RadialMenuAction{};
      snapItem.label = tr("Snap Vertices to Grid");
      snapItem.icon = loadSVGIcon("VertexTool.svg");
      snapItem.enabled =
        mapWindow != nullptr && (mapWindow->canSnapVertices() || clickedIsGeometry);
      snapItem.callback = [self, win, state]() {
        if (!self || !win)
        {
          return;
        }
        PopupMenuState::ensureClickedNodeSelected(self, state);
        win->snapVerticesToGrid();
      };
      sector.items.push_back(std::move(snapItem));
    }
    {
      auto safeSnapItem = RadialMenuAction{};
      safeSnapItem.label = tr("Safe Snap Vertices to Grid");
      safeSnapItem.icon = loadSVGIcon("VertexTool.svg");
      safeSnapItem.enabled =
        mapWindow != nullptr && (mapWindow->canSnapVertices() || clickedIsGeometry);
      safeSnapItem.callback = [self, win, state]() {
        if (!self || !win)
        {
          return;
        }
        PopupMenuState::ensureClickedNodeSelected(self, state);
        win->safeSnapVerticesToGrid();
      };
      sector.items.push_back(std::move(safeSnapItem));
    }

    return sector;
  }

  if (categoryId == QStringLiteral("brush_shape"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("Brush / Shape");
    sector.icon = loadSVGIcon("BrushTool.svg");
    sector.hasActiveTool =
      m_toolBox.assembleBrushToolActive() || m_toolBox.assemblePatchToolActive()
      || m_toolBox.curveShapeToolActive();

    const bool canAssembleBrush = m_toolBox.canToggleAssembleBrushTool();
    const bool brushActive = m_toolBox.assembleBrushToolActive();
    const auto activeShapeKind = m_toolBox.assembleBrushTool().shapeKind();

    {
      auto freeform = RadialMenuAction{};
      freeform.label = tr("Freeform Brush");
      freeform.icon = loadSVGIcon("BrushTool.svg");
      freeform.enabled = canAssembleBrush;
      freeform.checked = brushActive && !activeShapeKind.has_value();
      freeform.callback = [self, state]() {
        PopupMenuState::activateBrushShape(self, state, std::nullopt);
      };
      sector.items.push_back(std::move(freeform));
    }

    sector.items.push_back(RadialMenuAction::separator());

    struct ShapeEntry
    {
      DrawShapeToolExtensionKind kind;
      const char* label;
      const char* iconFile;
    };
    constexpr ShapeEntry shapeEntries[] = {
      {DrawShapeToolExtensionKind::Cuboid, "Cuboid", "ShapeTool_Cuboid.svg"},
      {DrawShapeToolExtensionKind::Stairs, "Stairs", "ShapeTool_Stairs.svg"},
      {DrawShapeToolExtensionKind::Arch, "Arch", "ShapeTool_Arch.svg"},
      {DrawShapeToolExtensionKind::Cylinder, "Cylinder", "ShapeTool_Cylinder.svg"},
      {DrawShapeToolExtensionKind::Cone, "Cone", "ShapeTool_Cone.svg"},
      {DrawShapeToolExtensionKind::UvSphere, "UV Sphere", "ShapeTool_UVSphere.svg"},
      {DrawShapeToolExtensionKind::IcoSphere, "Ico Sphere", "ShapeTool_IcoSphere.svg"},
      {DrawShapeToolExtensionKind::QuadSphere, "Quad Sphere", "ShapeTool_QuadSphere.svg"},
    };
    for (const auto& entry : shapeEntries)
    {
      auto item = RadialMenuAction{};
      item.label = tr(entry.label);
      item.icon = loadSVGIcon(entry.iconFile);
      item.enabled = canAssembleBrush;
      item.checked = brushActive && activeShapeKind == entry.kind;
      item.callback = [self, state, kind = entry.kind]() {
        PopupMenuState::activateBrushShape(self, state, kind);
      };
      sector.items.push_back(std::move(item));
    }

    sector.items.push_back(RadialMenuAction::separator());

    {
      auto patchItem = RadialMenuAction{};
      patchItem.label = tr("Bezier Patch");
      patchItem.icon = loadSVGIcon("PatchTool.svg");
      patchItem.enabled = m_toolBox.canToggleAssemblePatchTool();
      patchItem.checked = m_toolBox.assemblePatchToolActive();
      patchItem.callback = [self, state]() {
        PopupMenuState::activateToolWithAutoSelect(
          self,
          state,
          [](MapViewBase& v) { return v.m_toolBox.canToggleAssemblePatchTool(); },
          [](MapViewBase& v) { return v.m_toolBox.assemblePatchToolActive(); },
          [](MapViewBase& v) { v.m_toolBox.toggleAssemblePatchTool(); },
          false);
      };
      sector.items.push_back(std::move(patchItem));
    }

    {
      auto curveItem = RadialMenuAction{};
      curveItem.label = tr("Curve Shape");
      curveItem.icon = loadSVGIcon("CurveShapeTool.svg");
      curveItem.enabled = m_toolBox.canToggleCurveShapeTool();
      curveItem.checked = m_toolBox.curveShapeToolActive();
      curveItem.callback = [self, state]() {
        PopupMenuState::activateToolWithAutoSelect(
          self,
          state,
          [](MapViewBase& v) { return v.m_toolBox.canToggleCurveShapeTool(); },
          [](MapViewBase& v) { return v.m_toolBox.curveShapeToolActive(); },
          [](MapViewBase& v) { v.m_toolBox.toggleCurveShapeTool(); },
          false);
      };
      sector.items.push_back(std::move(curveItem));
    }

    return sector;
  }

  if (categoryId == QStringLiteral("sculpt"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("Sculpt");
    sector.icon = loadSVGIcon("SculptPaintTool.svg");
    sector.enabled = m_toolBox.canToggleSculptPaintTool() || clickedIsGeometry;
    sector.hasActiveTool = m_toolBox.sculptPaintToolActive();
    sector.callback = [self, state]() {
      PopupMenuState::activateToolWithAutoSelect(
        self,
        state,
        [](MapViewBase& v) { return v.m_toolBox.canToggleSculptPaintTool(); },
        [](MapViewBase& v) { return v.m_toolBox.sculptPaintToolActive(); },
        [](MapViewBase& v) { v.m_toolBox.toggleSculptPaintTool(); });
    };
    return sector;
  }

  if (categoryId == QStringLiteral("create"))
  {
    const auto buildEntityGroupsActions =
      [this, self, state](
        const mdl::EntityDefinitionType defType, const bool enableBrush) {
        auto groupItems = std::vector<RadialMenuAction>{};
        const auto& curMap = m_document.map();
        for (const auto& group : curMap.entityDefinitionManager().groups())
        {
          auto creatableDefinitions =
            filterAndSort(group.definitions, defType, mdl::EntityDefinitionSortOrder::Name)
            | std::views::filter([](const auto* d) {
                return !kdl::cs::str_is_equal(
                  d->name, mdl::EntityPropertyValues::WorldspawnClassname);
              });

          if (!std::ranges::empty(creatableDefinitions))
          {
            auto groupAction = RadialMenuAction{};
            groupAction.label = QString::fromStdString(displayName(group));
            groupAction.enabled =
              defType == mdl::EntityDefinitionType::Point || enableBrush;

            for (const auto* definition : creatableDefinitions)
            {
              auto defAction = RadialMenuAction{};
              defAction.label =
                QString::fromStdString(std::string{mdl::getShortName(*definition)});
              const auto defName = definition->name;

              if (defType == mdl::EntityDefinitionType::Point)
              {
                defAction.enabled = curMap.editorContext().canChangeSelection();
                defAction.callback = [self, defName]() {
                  if (!self || !self->m_document.map().editorContext().canChangeSelection())
                  {
                    return;
                  }
                  if (
                    const auto* def =
                      self->m_document.map().entityDefinitionManager().definition(defName);
                    def && mdl::getType(*def) == mdl::EntityDefinitionType::Point
                    && def->pointEntityDefinition)
                  {
                    self->createPointEntity(*def);
                  }
                };
              }
              else
              {
                defAction.enabled = enableBrush;
                defAction.callback = [self, state, defName]() {
                  if (!self)
                  {
                    return;
                  }
                  if (!self->canCreateBrushEntity())
                  {
                    PopupMenuState::ensureClickedNodeSelected(self, state);
                  }
                  if (!self->canCreateBrushEntity())
                  {
                    return;
                  }
                  if (
                    const auto* def =
                      self->m_document.map().entityDefinitionManager().definition(defName);
                    def && mdl::getType(*def) == mdl::EntityDefinitionType::Brush)
                  {
                    self->createBrushEntity(*def);
                  }
                };
              }

              groupAction.submenu.push_back(std::move(defAction));
            }

            groupItems.push_back(std::move(groupAction));
          }
        }
        return groupItems;
      };

    auto& newNodeParent = findNewParentEntityForNodes(nodes, &currentPickResult);

    auto sector = RadialMenuSector{};
    sector.label = tr("Create");
    sector.icon = loadSVGIcon("Add.svg");

    const bool addFallbackLight = !hasQuickAccessId(QLatin1StringView{"create_light"});
    const bool addFallbackSound = !hasQuickAccessId(QLatin1StringView{"create_sound"});
    if (addFallbackLight || addFallbackSound)
    {
      const auto makeQuickEntityAction =
        [this, self, &map](
          const QString& label, const char* iconFile, const bool isLight) {
          const auto* entityDef =
            findQuickPointEntityDefinition(map.entityDefinitionManager(), isLight);
          auto item = RadialMenuAction{};
          item.label = label;
          item.icon = loadSVGIcon(iconFile);
          item.enabled = entityDef != nullptr && map.editorContext().canChangeSelection();
          if (entityDef)
          {
            const auto defName = entityDef->name;
            item.callback = [self, defName]() {
              if (!self || !self->m_document.map().editorContext().canChangeSelection())
              {
                return;
              }
              if (
                const auto* def =
                  self->m_document.map().entityDefinitionManager().definition(defName);
                def && mdl::getType(*def) == mdl::EntityDefinitionType::Point
                && def->pointEntityDefinition)
              {
                self->createPointEntity(*def);
              }
            };
          }
          return item;
        };

      if (addFallbackLight)
      {
        sector.items.push_back(
          makeQuickEntityAction(tr("Create Light"), "LightEditor.svg", true));
      }
      if (addFallbackSound)
      {
        sector.items.push_back(
          makeQuickEntityAction(tr("Create Sound"), "Add.svg", false));
      }
      sector.items.push_back(RadialMenuAction::separator());
    }

    {
      auto pointMenu = RadialMenuAction{};
      pointMenu.label = tr("Create Point Entity");
      pointMenu.submenu = buildEntityGroupsActions(mdl::EntityDefinitionType::Point, true);
      pointMenu.enabled =
        !pointMenu.submenu.empty() && map.editorContext().canChangeSelection();
      sector.items.push_back(std::move(pointMenu));
    }

    {
      const bool enableBrushEntity = canCreateBrushEntity() || clickedIsGeometry;
      auto brushMenu = RadialMenuAction{};
      brushMenu.label = tr("Designate Brush Entity");
      brushMenu.submenu =
        buildEntityGroupsActions(mdl::EntityDefinitionType::Brush, enableBrushEntity);
      brushMenu.enabled = !brushMenu.submenu.empty() && enableBrushEntity;
      sector.items.push_back(std::move(brushMenu));
    }

    auto contextualItems = std::vector<RadialMenuAction>{};

    if (map.selection().hasOnlyGeometryNodes())
    {
      auto structuralItem = RadialMenuAction{};
      structuralItem.label = tr("Make Structural");
      structuralItem.enabled = canMakeSelectionStructural();
      structuralItem.callback = [self]() {
        if (self && self->canMakeSelectionStructural())
        {
          self->makeSelectionStructural();
        }
      };
      contextualItems.push_back(std::move(structuralItem));

      const auto isEntity = newNodeParent.accept(kdl::overload(
        [](const mdl::WorldNode&) { return false; },
        [](const mdl::LayerNode&) { return false; },
        [](const mdl::GroupNode&) { return false; },
        [](const mdl::EntityNode&) { return true; },
        [](const mdl::BrushNode&) { return false; },
        [](const mdl::PatchNode&) { return false; }));

      if (isEntity && canReparentNodes(nodes, &newNodeParent))
      {
        auto moveToEntityItem = RadialMenuAction{};
        moveToEntityItem.label =
          tr("Move to Entity %1").arg(QString::fromStdString(newNodeParent.name()));
        moveToEntityItem.callback = [self, state]() {
          if (self && state && state->nodesValid)
          {
            self->moveSelectedNodesToEntity();
          }
        };
        contextualItems.push_back(std::move(moveToEntityItem));
      }
    }

    if (hitNode)
    {
      // brushes and patches report their containing entity, while a point entity is hit
      // directly
      const auto* entityNode = dynamic_cast<const mdl::EntityNodeBase*>(hitNode);
      if (!entityNode)
      {
        entityNode = mdl::findContainingEntity(hitNode);
      }

      if (entityNode && entityNode != &map.worldNode())
      {
        const auto classname = entityNode->entity().classname();
        auto selectAllItem = RadialMenuAction{};
        selectAllItem.label =
          tr("Select All %1").arg(QString::fromStdString(classname));
        selectAllItem.enabled = canSelectEntitiesWithClassname(map, classname);
        selectAllItem.callback = [self, classname]() {
          if (self && canSelectEntitiesWithClassname(self->m_document.map(), classname))
          {
            selectEntitiesWithClassname(self->m_document.map(), classname);
          }
        };
        contextualItems.push_back(std::move(selectAllItem));
      }
    }

    if (!contextualItems.empty())
    {
      sector.items.push_back(RadialMenuAction::separator());
      for (auto& item : contextualItems)
      {
        sector.items.push_back(std::move(item));
      }
    }

    return sector;
  }

  if (categoryId == QStringLiteral("groups"))
  {
    auto* currentGroup = map.editorContext().currentGroup();
    auto* newGroup = findNewGroupForObjects(nodes, &currentPickResult);
    auto* mergeGroup = findGroupToMergeGroupsInto(map.selection(), &currentPickResult);

    auto sector = RadialMenuSector{};
    sector.label = tr("Groups");
    sector.icon = loadSVGIcon("DuplicateObjects.svg");

    const size_t beforeFallbackGroupItems = sector.items.size();
    if (!hasQuickAccessId(QLatin1StringView{"group_objects"}))
    {
      addMainMenuAction(
        sector.items, "Menu/Edit/Group", tr("Group Objects"), "DuplicateObjects.svg");
    }
    if (!hasQuickAccessId(QLatin1StringView{"ungroup_objects"}))
    {
      addMainMenuAction(
        sector.items, "Menu/Edit/Ungroup", tr("Ungroup Objects"), "DuplicateObjects.svg");
    }
    if (!hasQuickAccessId(QLatin1StringView{"save_prefab"}))
    {
      addMainMenuAction(
        sector.items,
        "Menu/Edit/Save Selection as Prefab...",
        tr("Save Selection as Prefab..."),
        "Prefabs.svg");
    }
    if (sector.items.size() > beforeFallbackGroupItems)
    {
      sector.items.push_back(RadialMenuAction::separator());
    }

    {
      auto mergeItem = RadialMenuAction{};
      mergeItem.label =
        mergeGroup
          ? tr("Merge Groups into %1").arg(QString::fromStdString(mergeGroup->name()))
          : tr("Merge Groups");
      mergeItem.enabled = canMergeGroups(&currentPickResult);
      mergeItem.callback = [self, state]() {
        if (self && state && state->nodesValid && self->canMergeGroups())
        {
          self->mergeSelectedGroups();
        }
      };
      sector.items.push_back(std::move(mergeItem));
    }

    addMainMenuAction(sector.items, "Menu/Edit/Rename Groups");

    if (newGroup && canReparentNodes(nodes, newGroup))
    {
      auto addItem = RadialMenuAction{};
      addItem.label =
        tr("Add Objects to Group %1").arg(QString::fromStdString(newGroup->name()));
      addItem.callback = [self, state]() {
        if (self && state && state->nodesValid)
        {
          self->addSelectedObjectsToGroup();
        }
      };
      sector.items.push_back(std::move(addItem));
    }
    if (currentGroup && map.selection().hasNodes())
    {
      auto removeItem = RadialMenuAction{};
      removeItem.label =
        tr("Remove Objects from Group %1")
          .arg(QString::fromStdString(currentGroup->name()));
      removeItem.callback = [self, state]() {
        if (self && state && state->nodesValid)
        {
          self->removeSelectedObjectsFromGroup();
        }
      };
      sector.items.push_back(std::move(removeItem));
    }

    sector.items.push_back(RadialMenuAction::separator());

    // Linked group operations
    addMainMenuAction(sector.items, "Menu/Edit/Create Linked Duplicate");
    addMainMenuAction(sector.items, "Menu/Edit/Select Linked Groups");
    addMainMenuAction(sector.items, "Menu/Edit/Separate Linked Groups");
    addMainMenuAction(sector.items, "Menu/Edit/Extract Linked Groups");

    sector.items.push_back(RadialMenuAction::separator());

    // Layer operations
    const auto selectedObjectLayers = mdl::collectContainingLayersUserSorted(nodes);

    {
      auto moveToLayerItem = RadialMenuAction{};
      moveToLayerItem.label = tr("Move to Layer");
      for (auto* layerNode : map.worldNode().allLayersUserSorted())
      {
        auto layerItem = RadialMenuAction{};
        layerItem.label = QString::fromStdString(layerNode->name());
        layerItem.enabled = canMoveSelectedNodesToLayer(map, layerNode);
        layerItem.callback = [self, state, layerNode]() {
          if (!self || !state || !state->nodesValid)
          {
            return;
          }
          auto& curMap = self->m_document.map();
          if (
            PopupMenuState::isValidLayer(curMap, layerNode)
            && canMoveSelectedNodesToLayer(curMap, layerNode))
          {
            moveSelectedNodesToLayer(curMap, layerNode);
          }
        };
        moveToLayerItem.submenu.push_back(std::move(layerItem));
      }
      moveToLayerItem.enabled = std::ranges::any_of(
        moveToLayerItem.submenu, [](const auto& action) { return action.enabled; });
      sector.items.push_back(std::move(moveToLayerItem));
    }

    if (selectedObjectLayers.size() == 1u)
    {
      auto* layerNode = selectedObjectLayers[0];
      auto activeItem = RadialMenuAction{};
      activeItem.label =
        tr("Make Layer %1 Active").arg(QString::fromStdString(layerNode->name()));
      activeItem.enabled = canSetCurrentLayer(map, layerNode);
      activeItem.callback = [self, state, layerNode]() {
        if (!self || !state || !state->nodesValid)
        {
          return;
        }
        auto& curMap = self->m_document.map();
        if (
          PopupMenuState::isValidLayer(curMap, layerNode)
          && canSetCurrentLayer(curMap, layerNode))
        {
          setCurrentLayer(curMap, layerNode);
        }
      };
      sector.items.push_back(std::move(activeItem));
    }
    else
    {
      auto makeLayerActiveItem = RadialMenuAction{};
      makeLayerActiveItem.label = tr("Make Layer Active");
      for (auto* layerNode : selectedObjectLayers)
      {
        auto layerItem = RadialMenuAction{};
        layerItem.label = QString::fromStdString(layerNode->name());
        layerItem.enabled = canSetCurrentLayer(map, layerNode);
        layerItem.callback = [self, state, layerNode]() {
          if (!self || !state || !state->nodesValid)
          {
            return;
          }
          auto& curMap = self->m_document.map();
          if (
            PopupMenuState::isValidLayer(curMap, layerNode)
            && canSetCurrentLayer(curMap, layerNode))
          {
            setCurrentLayer(curMap, layerNode);
          }
        };
        makeLayerActiveItem.submenu.push_back(std::move(layerItem));
      }
      makeLayerActiveItem.enabled = !makeLayerActiveItem.submenu.empty();
      sector.items.push_back(std::move(makeLayerActiveItem));
    }

    {
      auto hideItem = RadialMenuAction{};
      hideItem.label = tr("Hide Layers");
      hideItem.enabled = canHideLayers(selectedObjectLayers);
      hideItem.callback = [self, state, selectedObjectLayers]() {
        if (!self || !state || !state->nodesValid)
        {
          return;
        }
        auto& curMap = self->m_document.map();
        const auto validLayers =
          PopupMenuState::filterValidLayers(curMap, selectedObjectLayers);
        if (!validLayers.empty() && canHideLayers(validLayers))
        {
          hideLayers(curMap, validLayers);
        }
      };
      sector.items.push_back(std::move(hideItem));
    }

    {
      auto isolateItem = RadialMenuAction{};
      isolateItem.label = tr("Isolate Layers");
      isolateItem.enabled = canIsolateLayers(map, selectedObjectLayers);
      isolateItem.callback = [self, state, selectedObjectLayers]() {
        if (!self || !state || !state->nodesValid)
        {
          return;
        }
        auto& curMap = self->m_document.map();
        const auto validLayers =
          PopupMenuState::filterValidLayers(curMap, selectedObjectLayers);
        if (!validLayers.empty() && canIsolateLayers(curMap, validLayers))
        {
          isolateLayers(curMap, validLayers);
        }
      };
      sector.items.push_back(std::move(isolateItem));
    }

    {
      auto selectLayersItem = RadialMenuAction{};
      selectLayersItem.label = tr("Select All in Layers");
      selectLayersItem.enabled = canSelectAllInLayers(map, selectedObjectLayers);
      selectLayersItem.callback = [self, state, selectedObjectLayers]() {
        if (!self || !state || !state->nodesValid)
        {
          return;
        }
        auto& curMap = self->m_document.map();
        const auto validLayers =
          PopupMenuState::filterValidLayers(curMap, selectedObjectLayers);
        if (!validLayers.empty() && canSelectAllInLayers(curMap, validLayers))
        {
          selectAllInLayers(curMap, validLayers);
        }
      };
      sector.items.push_back(std::move(selectLayersItem));
    }

    return sector;
  }

  if (categoryId == QStringLiteral("surface"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("Surface");
    sector.icon = loadSVGIcon("FaceInspector.svg");

    const auto& hit = currentPickResult.first(
      type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
    std::optional<std::string> hitMaterialName;
    if (const auto faceHandle = mdl::hitToFaceHandle(hit))
    {
      hitMaterialName = faceHandle->face().materialName();
    }
    else if (hit.type() == mdl::PatchNode::PatchHitType)
    {
      if (const auto* patchNode = dynamic_cast<const mdl::PatchNode*>(mdl::hitToNode(hit)))
      {
        hitMaterialName = patchNode->patch().materialName();
      }
    }

    if (hitMaterialName)
    {
      const auto materialName = *hitMaterialName;
      auto revealItem = RadialMenuAction{};
      revealItem.label =
        tr("Reveal %1 in Material Browser").arg(QString::fromStdString(materialName));
      revealItem.enabled = mapWindow != nullptr;
      revealItem.callback = [self, win, materialName]() {
        if (self && win)
        {
          const auto* material =
            self->m_document.map().materialManager().material(materialName);
          win->revealMaterial(material);
        }
      };
      sector.items.push_back(std::move(revealItem));

      auto copyItem = RadialMenuAction{};
      copyItem.label = tr("Copy Material Name");
      copyItem.callback = [materialName]() {
        if (auto* clipboard = QApplication::clipboard())
        {
          clipboard->setText(QString::fromStdString(materialName));
        }
      };
      sector.items.push_back(std::move(copyItem));

      sector.items.push_back(RadialMenuAction::separator());
    }

    {
      auto faceInspectorItem = RadialMenuAction{};
      faceInspectorItem.label = tr("Face Inspector");
      faceInspectorItem.icon = loadSVGIcon("FaceInspector.svg");
      faceInspectorItem.enabled = mapWindow != nullptr;
      faceInspectorItem.callback = [win]() {
        if (win)
        {
          win->showSidebarPanel(QString::fromLatin1(FaceInspector::PanelId));
        }
      };
      sector.items.push_back(std::move(faceInspectorItem));
    }

    const auto canConvertPatches =
      mdl::hasPatchSupport(map.worldNode().mapFormat())
      && !map.selection().allBrushes().empty();
    const auto canInvertPatches = !map.selection().allPatches().empty();
    const auto canWrapUv =
      (mdl::isParallelUvCoordSystem(map.worldNode().mapFormat())
       && map.selection().hasAnyBrushFaces())
      || !map.selection().allPatches().empty();

    if (canConvertPatches || canInvertPatches || canWrapUv)
    {
      sector.items.push_back(RadialMenuAction::separator());
      if (canConvertPatches)
      {
        addMainMenuAction(
          sector.items, "Menu/Edit/Convert and Merge Brushes to Patches");
      }
      if (canInvertPatches)
      {
        addMainMenuAction(sector.items, "Menu/Edit/Invert Patch Facing");
      }
      if (canWrapUv)
      {
        auto wrapUvItem = RadialMenuAction{};
        wrapUvItem.label = tr("Wrap UV");
        for (const auto* path : {
               "Menu/Edit/Wrap UV/Cylindrical",
               "Menu/Edit/Wrap UV/Spherical",
               "Menu/Edit/Wrap UV/Planar",
               "Menu/Edit/Wrap UV/Box",
             })
        {
          addMainMenuAction(wrapUvItem.submenu, path);
        }
        wrapUvItem.enabled = !wrapUvItem.submenu.empty();
        sector.items.push_back(std::move(wrapUvItem));
      }
    }

    return sector;
  }

  if (categoryId == QStringLiteral("edit"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("Edit / Selection");
    sector.icon = loadSVGIcon("DuplicateObjects.svg");

    addMainMenuAction(
      sector.items, "Menu/Edit/Duplicate", tr("Duplicate"), "DuplicateObjects.svg");
    addMainMenuAction(sector.items, "Menu/Edit/Delete", tr("Delete"), "Remove.svg");
    sector.items.push_back(RadialMenuAction::separator());
    addMainMenuAction(sector.items, "Menu/Edit/Cut", tr("Cut"));
    addMainMenuAction(sector.items, "Menu/Edit/Copy", tr("Copy"));
    addMainMenuAction(sector.items, "Menu/Edit/Paste", tr("Paste"));
    sector.items.push_back(RadialMenuAction::separator());
    addMainMenuAction(
      sector.items,
      "Controls/Map view/Flip objects horizontally",
      tr("Flip Horizontally"),
      "FlipHorizontally.svg");
    addMainMenuAction(
      sector.items,
      "Controls/Map view/Flip objects vertically",
      tr("Flip Vertically"),
      "FlipVertically.svg");
    sector.items.push_back(RadialMenuAction::separator());
    addMainMenuAction(
      sector.items, "Menu/View/Hide", tr("Hide Selected"), "Hidden.svg");
    addMainMenuAction(
      sector.items, "Menu/View/Isolate", tr("Isolate Selected"), "Hidden.svg");
    addMainMenuAction(
      sector.items, "Menu/View/Show All", tr("Unhide All"), "Hidden.svg");

    return sector;
  }

  if (categoryId == QStringLiteral("view"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("View / Panels");
    sector.icon = loadSVGIcon("ViewPreferences.svg");

    const auto addPanelItem =
      [mapWindow, win, &sector](
        const QString& label, const QString& panelId, const std::filesystem::path& iconPath) {
        auto item = RadialMenuAction{};
        item.label = label;
        item.icon = !iconPath.empty() ? loadSVGIcon(iconPath)
                                      : loadSVGIcon("ViewPreferences.svg");
        item.enabled = mapWindow != nullptr;
        if (mapWindow && mapWindow->sidebarManager())
        {
          if (auto* toggleAction = mapWindow->sidebarManager()->toggleAction(panelId))
          {
            item.checked = toggleAction->isChecked();
          }
        }
        item.callback = [win, panelId]() {
          if (win)
          {
            win->showSidebarPanel(panelId);
          }
        };
        sector.items.push_back(std::move(item));
      };

    if (mapWindow && mapWindow->sidebarManager() && !mapWindow->sidebarManager()->panels().empty())
    {
      for (const auto* panel : mapWindow->sidebarManager()->panels())
      {
        if (panel)
        {
          addPanelItem(panel->title(), panel->panelId(), panel->iconPath());
        }
      }
    }
    else
    {
      addPanelItem(tr("Map Inspector"), QString::fromLatin1(MapInspector::PanelId), "MapInspector.svg");
      addPanelItem(tr("Entity Palette"), QString::fromLatin1(EntityInspector::PanelId), "EntityInspector.svg");
      addPanelItem(tr("Face Inspector"), QString::fromLatin1(FaceInspector::PanelId), "FaceInspector.svg");
      addPanelItem(tr("Console"), QString::fromLatin1(Console::PanelId), "Console.svg");
      addPanelItem(tr("Issues"), QString::fromLatin1(IssueBrowser::PanelId), "Issues.svg");
    }

    sector.items.push_back(RadialMenuAction::separator());

    addMainMenuAction(
      sector.items,
      "Menu/View/Camera/Focus on Selection",
      tr("Center Camera on Selection"),
      "ViewPreferences.svg");

    return sector;
  }

  // Fallback for unknown category IDs (should not occur after normalization)
  return buildRadialSectorForCategory(
    QStringLiteral("geometry"), config, state, currentPickResult);
}

std::vector<RadialMenuSector> MapViewBase::buildRadialMenuSectors(
  const RadialMenuConfigData& config,
  const std::shared_ptr<PopupMenuState>& state,
  const mdl::PickResult& currentPickResult)
{
  initPopupMenuState(state, currentPickResult);

  auto sectors = std::vector<RadialMenuSector>{};
  sectors.reserve(config.wedgeCategoryIds.size());
  for (const auto& categoryId : config.wedgeCategoryIds)
  {
    sectors.push_back(
      buildRadialSectorForCategory(categoryId, config, state, currentPickResult));
  }
  return sectors;
}

std::vector<RadialMenuAction> MapViewBase::buildRadialMenuQuickAccess(
  const RadialMenuConfigData& config,
  const std::shared_ptr<PopupMenuState>& state,
  const mdl::PickResult& currentPickResult)
{
  initPopupMenuState(state, currentPickResult);

  auto self = QPointer<MapViewBase>{this};
  auto* mapWindow = dynamic_cast<MapWindow*>(window());
  auto win = QPointer<MapWindow>{mapWindow};
  const auto& map = m_document.map();
  const bool clickedIsGeometry = state->clickedIsGeometry;

  const auto makeMainMenuAction =
    [mapWindow, win](
      const std::filesystem::path& path,
      const QString& label,
      const char* fallbackIconFile) {
      auto item = RadialMenuAction{};
      item.label = label;
      item.icon = fallbackIconFile ? loadSVGIcon(fallbackIconFile) : QIcon{};
      item.enabled = false;
      if (mapWindow)
      {
        if (auto* qAct = mapWindow->findAction(path))
        {
          if (!qAct->icon().isNull())
          {
            item.icon = qAct->icon();
          }
          item.enabled = qAct->isEnabled();
          item.checked = qAct->isCheckable() && qAct->isChecked();
          item.callback = [win, path]() {
            if (win)
            {
              if (auto* a = win->findAction(path); a && a->isEnabled())
              {
                a->trigger();
              }
            }
          };
        }
      }
      return item;
    };

  auto items = std::vector<RadialMenuAction>{};
  items.reserve(config.quickAccessIds.size());

  for (const auto& id : config.quickAccessIds)
  {
    if (id == QStringLiteral("properties"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Properties");
      item.icon = loadSVGIcon("EntityInspector.svg");
      item.enabled = mapWindow != nullptr;
      item.callback = [self, win, state]() {
        if (!self || !win)
        {
          return;
        }
        PopupMenuState::ensureClickedNodeSelected(self, state);
        win->openEntityProperties();
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("create_light"))
    {
      const auto* lightDef =
        findQuickPointEntityDefinition(map.entityDefinitionManager(), true);
      auto item = RadialMenuAction{};
      item.label = tr("Create Light");
      item.icon = loadSVGIcon("LightEditor.svg");
      item.enabled = lightDef != nullptr && map.editorContext().canChangeSelection();
      if (lightDef)
      {
        const auto defName = lightDef->name;
        item.callback = [self, defName]() {
          if (!self || !self->m_document.map().editorContext().canChangeSelection())
          {
            return;
          }
          if (
            const auto* def =
              self->m_document.map().entityDefinitionManager().definition(defName);
            def && mdl::getType(*def) == mdl::EntityDefinitionType::Point
            && def->pointEntityDefinition)
          {
            self->createPointEntity(*def);
          }
        };
      }
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("create_sound"))
    {
      const auto* soundDef =
        findQuickPointEntityDefinition(map.entityDefinitionManager(), false);
      auto item = RadialMenuAction{};
      item.label = tr("Create Sound");
      item.icon = loadSVGIcon("Add.svg");
      item.enabled = soundDef != nullptr && map.editorContext().canChangeSelection();
      if (soundDef)
      {
        const auto defName = soundDef->name;
        item.callback = [self, defName]() {
          if (!self || !self->m_document.map().editorContext().canChangeSelection())
          {
            return;
          }
          if (
            const auto* def =
              self->m_document.map().entityDefinitionManager().definition(defName);
            def && mdl::getType(*def) == mdl::EntityDefinitionType::Point
            && def->pointEntityDefinition)
          {
            self->createPointEntity(*def);
          }
        };
      }
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("group_objects"))
    {
      items.push_back(makeMainMenuAction(
        "Menu/Edit/Group", tr("Group Objects"), "DuplicateObjects.svg"));
    }
    else if (id == QStringLiteral("ungroup_objects"))
    {
      items.push_back(makeMainMenuAction(
        "Menu/Edit/Ungroup", tr("Ungroup Objects"), "DuplicateObjects.svg"));
    }
    else if (id == QStringLiteral("save_prefab"))
    {
      items.push_back(makeMainMenuAction(
        "Menu/Edit/Save Selection as Prefab...",
        tr("Save Selection as Prefab..."),
        "Prefabs.svg"));
    }
    else if (id == QStringLiteral("duplicate"))
    {
      items.push_back(makeMainMenuAction(
        "Menu/Edit/Duplicate", tr("Duplicate"), "DuplicateObjects.svg"));
    }
    else if (id == QStringLiteral("delete"))
    {
      items.push_back(makeMainMenuAction("Menu/Edit/Delete", tr("Delete"), "Remove.svg"));
    }
    else if (id == QStringLiteral("make_structural"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Make Structural");
      item.icon = loadSVGIcon("BrushTool.svg");
      item.enabled = canMakeSelectionStructural();
      item.callback = [self]() {
        if (self && self->canMakeSelectionStructural())
        {
          self->makeSelectionStructural();
        }
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("snap_vertices_to_grid"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Snap Vertices to Grid");
      item.icon = loadSVGIcon("VertexTool.svg");
      item.enabled =
        mapWindow != nullptr && (mapWindow->canSnapVertices() || clickedIsGeometry);
      item.callback = [self, win, state]() {
        if (!self || !win)
        {
          return;
        }
        PopupMenuState::ensureClickedNodeSelected(self, state);
        win->snapVerticesToGrid();
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("safe_snap_vertices_to_grid"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Safe Snap Vertices to Grid");
      item.icon = loadSVGIcon("VertexTool.svg");
      item.enabled =
        mapWindow != nullptr && (mapWindow->canSnapVertices() || clickedIsGeometry);
      item.callback = [self, win, state]() {
        if (!self || !win)
        {
          return;
        }
        PopupMenuState::ensureClickedNodeSelected(self, state);
        win->safeSnapVerticesToGrid();
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("texture_lock"))
    {
      items.push_back(makeMainMenuAction(
        "Menu/Edit/Texture Lock", tr("Texture Lock"), "AlignmentLock.svg"));
    }
    else if (id == QStringLiteral("uv_lock"))
    {
      items.push_back(
        makeMainMenuAction("Menu/Edit/UV Lock", tr("UV Lock"), "UVLock.svg"));
    }
    else if (id == QStringLiteral("face_inspector"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Face Inspector");
      item.icon = loadSVGIcon("FaceInspector.svg");
      item.enabled = mapWindow != nullptr;
      item.callback = [win]() {
        if (win)
        {
          win->showSidebarPanel(QString::fromLatin1(FaceInspector::PanelId));
        }
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("sculpt_tool"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Sculpt Tool");
      item.icon = loadSVGIcon("SculptPaintTool.svg");
      item.enabled = m_toolBox.canToggleSculptPaintTool() || clickedIsGeometry;
      item.checked = m_toolBox.sculptPaintToolActive();
      item.callback = [self, state]() {
        PopupMenuState::activateToolWithAutoSelect(
          self,
          state,
          [](MapViewBase& v) { return v.m_toolBox.canToggleSculptPaintTool(); },
          [](MapViewBase& v) { return v.m_toolBox.sculptPaintToolActive(); },
          [](MapViewBase& v) { v.m_toolBox.toggleSculptPaintTool(); });
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("clip_tool"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Clip / Inset Tool");
      item.icon = loadSVGIcon("ClipTool.svg");
      item.enabled = m_toolBox.canToggleClipTool() || clickedIsGeometry;
      item.checked = m_toolBox.clipToolActive();
      item.callback = [self, state]() {
        PopupMenuState::activateToolWithAutoSelect(
          self,
          state,
          [](MapViewBase& v) { return v.m_toolBox.canToggleClipTool(); },
          [](MapViewBase& v) { return v.m_toolBox.clipToolActive(); },
          [](MapViewBase& v) { v.m_toolBox.toggleClipTool(); });
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("brush_tool"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Brush Tool");
      item.icon = loadSVGIcon("BrushTool.svg");
      item.enabled = m_toolBox.canToggleAssembleBrushTool();
      item.checked = m_toolBox.assembleBrushToolActive();
      item.callback = [self]() {
        if (self)
        {
          self->m_toolBox.activateAssembleBrushTool();
        }
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("curve_shape"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Curve Shape");
      item.icon = loadSVGIcon("CurveShapeTool.svg");
      item.enabled = m_toolBox.canToggleCurveShapeTool();
      item.checked = m_toolBox.curveShapeToolActive();
      item.callback = [self, state]() {
        PopupMenuState::activateToolWithAutoSelect(
          self,
          state,
          [](MapViewBase& v) { return v.m_toolBox.canToggleCurveShapeTool(); },
          [](MapViewBase& v) { return v.m_toolBox.curveShapeToolActive(); },
          [](MapViewBase& v) { v.m_toolBox.toggleCurveShapeTool(); },
          false);
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("flip_h"))
    {
      items.push_back(makeMainMenuAction(
        "Controls/Map view/Flip objects horizontally",
        tr("Flip Horizontally"),
        "FlipHorizontally.svg"));
    }
    else if (id == QStringLiteral("flip_v"))
    {
      items.push_back(makeMainMenuAction(
        "Controls/Map view/Flip objects vertically",
        tr("Flip Vertically"),
        "FlipVertically.svg"));
    }
    else if (id == QStringLiteral("hide_selected"))
    {
      items.push_back(
        makeMainMenuAction("Menu/View/Hide", tr("Hide Selected"), "Hidden.svg"));
    }
    else if (id == QStringLiteral("isolate_selected"))
    {
      items.push_back(
        makeMainMenuAction("Menu/View/Isolate", tr("Isolate Selected"), "Hidden.svg"));
    }
    else if (id == QStringLiteral("unhide_all"))
    {
      items.push_back(
        makeMainMenuAction("Menu/View/Show All", tr("Unhide All"), "Hidden.svg"));
    }
    else if (id == QStringLiteral("center_camera"))
    {
      items.push_back(makeMainMenuAction(
        "Menu/View/Camera/Focus on Selection",
        tr("Center Camera on Selection"),
        "ViewPreferences.svg"));
    }
    else if (const auto* desc = findToolDescriptor(id.toStdString()))
    {
      auto item = RadialMenuAction{};
      item.label = QString::fromStdString(desc->label);
      item.icon = !desc->iconFile.empty() ? loadSVGIcon(desc->iconFile) : QIcon{};
      const bool autoSelect = desc->activationKind != ToolActivationKind::Creation;
      item.enabled = (desc->canActivate && desc->canActivate(m_toolBox))
                     || (autoSelect && clickedIsGeometry);
      item.checked = desc->isActive && desc->isActive(m_toolBox);
      item.callback = [self, state, desc, autoSelect]() {
        if (!self || !desc)
        {
          return;
        }
        PopupMenuState::activateToolWithAutoSelect(
          self,
          state,
          [desc](MapViewBase& v) {
            return desc->canActivate && desc->canActivate(v.m_toolBox);
          },
          [desc](MapViewBase& v) {
            return desc->isActive && desc->isActive(v.m_toolBox);
          },
          [desc](MapViewBase& v) {
            if (desc->arm)
            {
              desc->arm(v.m_toolBox);
            }
          },
          autoSelect);
      };
      items.push_back(std::move(item));
    }
  }

  return items;
}

void MapViewBase::showPopupMenuLater()
{
  m_popupMenuPending = false;
  if (m_popupMenuOpen)
  {
    return;
  }

  auto self = QPointer<MapViewBase>{this};
  struct PopupOpenGuard
  {
    QPointer<MapViewBase> view;
    explicit PopupOpenGuard(MapViewBase* v)
      : view{v}
    {
      if (view)
      {
        view->m_popupMenuOpen = true;
      }
    }
    ~PopupOpenGuard()
    {
      if (view)
      {
        view->m_popupMenuOpen = false;
      }
    }
  };
  const auto openGuard = PopupOpenGuard{this};

  beforePopupMenu();

  auto state = std::make_shared<PopupMenuState>();
  const auto& currentPick = pickResult();
  const auto config = parseRadialMenuConfig(pref(Preferences::RadialMenuConfig));
  auto sectors = buildRadialMenuSectors(config, state, currentPick);
  auto quickAccess = buildRadialMenuQuickAccess(config, state, currentPick);

  auto radialMenu =
    RadialMenuWidget{std::move(sectors), std::move(quickAccess), nullptr};
  if (auto* app = QCoreApplication::instance())
  {
    connect(
      app, &QCoreApplication::aboutToQuit, &radialMenu, &RadialMenuWidget::dismiss);
  }
  connect(this, &QObject::destroyed, &radialMenu, &RadialMenuWidget::dismiss);

  radialMenu.exec(QCursor::pos());
  state->validityConn.disconnect();

  if (!self)
  {
    return;
  }

  // Generate a synthetic mouse move event to update the mouse position after the popup
  // menu closes.
  if (auto* topWin = window())
  {
    const auto screenPos = QCursor::pos();
    const auto windowPos = topWin->mapFromGlobal(screenPos);
    const auto localPos = mapFromGlobal(screenPos);
    auto mouseEvent = QMouseEvent(
      QEvent::MouseMove,
      localPos,
      windowPos,
      screenPos,
      Qt::NoButton,
      Qt::NoButton,
      Qt::NoModifier,
      Qt::MouseEventSynthesizedByApplication);
    mouseMoveEvent(&mouseEvent);
  }
}

void MapViewBase::beforePopupMenu() {}

/**
 * Forward drag and drop events from QWidget to ToolBoxConnector, except local image
 * file drops which route to Material Assembler (D-MA-7).
 */
void MapViewBase::dragEnterEvent(QDragEnterEvent* dragEnterEvent)
{
  m_draggingMaterialImages = false;
  if (dragEnterEvent->mimeData()->hasUrls())
  {
    const auto urls = dragEnterEvent->mimeData()->urls();
    const bool hasImages = std::ranges::any_of(urls, [](const auto& url) {
      return url.isLocalFile()
             && MaterialAssemblerWidget::isSupportedMaterialImagePath(
               pathFromQString(url.toLocalFile()));
    });
    if (hasImages)
    {
      m_draggingMaterialImages = true;
      dragEnterEvent->acceptProposedAction();
      return;
    }
  }

  if (dragEnter(
        static_cast<float>(dragEnterEvent->position().x()),
        static_cast<float>(dragEnterEvent->position().y()),
        dragEnterEvent->mimeData()->text().toStdString()))
  {
    dragEnterEvent->acceptProposedAction();
  }
}

void MapViewBase::dragLeaveEvent(QDragLeaveEvent*)
{
  if (m_draggingMaterialImages)
  {
    m_draggingMaterialImages = false;
    return;
  }
  dragLeave();
}

void MapViewBase::dragMoveEvent(QDragMoveEvent* dragMoveEvent)
{
  if (m_draggingMaterialImages)
  {
    dragMoveEvent->acceptProposedAction();
    return;
  }

  dragMove(
    static_cast<float>(dragMoveEvent->position().x()),
    static_cast<float>(dragMoveEvent->position().y()),
    dragMoveEvent->mimeData()->text().toStdString());
  dragMoveEvent->acceptProposedAction();
}

void MapViewBase::dropEvent(QDropEvent* dropEvent)
{
  m_draggingMaterialImages = false;
  if (dropEvent->mimeData()->hasUrls())
  {
    auto imagePaths = std::vector<std::filesystem::path>{};
    for (const auto& url : dropEvent->mimeData()->urls())
    {
      if (url.isLocalFile())
      {
        const auto path = pathFromQString(url.toLocalFile());
        if (MaterialAssemblerWidget::isSupportedMaterialImagePath(path))
        {
          imagePaths.push_back(path);
        }
      }
    }
    if (!imagePaths.empty())
    {
      dropEvent->acceptProposedAction();
      if (auto* mapWindow = qobject_cast<MapWindow*>(window()))
      {
        QTimer::singleShot(
          0,
          mapWindow,
          [win = QPointer<MapWindow>{mapWindow}, paths = std::move(imagePaths)]() {
            if (win)
            {
              win->importDroppedMaterialImages(paths);
            }
          });
      }
      return;
    }
  }

  dragDrop(
    static_cast<float>(dropEvent->position().x()),
    static_cast<float>(dropEvent->position().y()),
    dropEvent->mimeData()->text().toStdString());
  dropEvent->acceptProposedAction();
}

QMenu* MapViewBase::makeEntityGroupsMenu(const mdl::EntityDefinitionType type)
{
  auto* menu = new QMenu{};

  switch (type)
  {
  case mdl::EntityDefinitionType::Point:
    menu->setTitle(tr("Create Point Entity"));
    break;
  case mdl::EntityDefinitionType::Brush:
    menu->setTitle(tr("Designate Brush Entity"));
    break;
  }

  const auto enableMakeBrushEntity = canCreateBrushEntity();

  const auto& map = m_document.map();
  for (const auto& group : map.entityDefinitionManager().groups())
  {
    auto creatableDefinitions =
      filterAndSort(group.definitions, type, mdl::EntityDefinitionSortOrder::Name)
      | std::views::filter([](const auto* d) {
          return !kdl::cs::str_is_equal(
            d->name, mdl::EntityPropertyValues::WorldspawnClassname);
        });

    if (!std::ranges::empty(creatableDefinitions))
    {
      const auto groupName = QString::fromStdString(displayName(group));
      auto* groupMenu = new QMenu{groupName};

      for (const auto* definition : creatableDefinitions)
      {
        const auto label =
          QString::fromStdString(std::string{mdl::getShortName(*definition)});
        QAction* action = nullptr;

        switch (type)
        {
        case mdl::EntityDefinitionType::Point:
          action = groupMenu->addAction(
            label, this, qOverload<>(&MapViewBase::createPointEntity));
          break;
        case mdl::EntityDefinitionType::Brush:
          action = groupMenu->addAction(
            label, this, qOverload<>(&MapViewBase::createBrushEntity));
          action->setEnabled(enableMakeBrushEntity);
          break;
        }

        action->setData(QVariant::fromValue(QString::fromStdString(definition->name)));
      }

      menu->addMenu(groupMenu);
    }
  }

  return menu;
}

void MapViewBase::addSelectedObjectsToGroup()
{
  auto& map = m_document.map();
  const auto nodes = map.selection().nodes;
  if (nodes.empty())
  {
    return;
  }

  auto* newGroup = findNewGroupForObjects(nodes);
  if (newGroup == nullptr)
  {
    return;
  }

  auto transaction = mdl::Transaction{map, "Add Objects to Group"};
  reparentNodes(nodes, newGroup, true);
  deselectAll(map);
  selectNodes(map, {newGroup});
  transaction.commit();
}

void MapViewBase::removeSelectedObjectsFromGroup()
{
  auto& map = m_document.map();
  const auto& editorContext = map.editorContext();

  const auto nodes = map.selection().nodes;
  auto* currentGroup = editorContext.currentGroup();
  auto* targetLayer = editorContext.currentLayer();
  if (currentGroup == nullptr || targetLayer == nullptr || nodes.empty())
  {
    return;
  }

  auto transaction = mdl::Transaction{map, "Remove Objects from Group"};
  reparentNodes(nodes, targetLayer, true);

  while (editorContext.currentGroup())
  {
    closeGroup(map);
  }
  selectNodes(map, nodes);
  transaction.commit();
}

mdl::Node* MapViewBase::findNewGroupForObjects(
  const std::vector<mdl::Node*>& nodes, const mdl::PickResult* pickResultOverride) const
{
  using namespace mdl::HitFilters;

  const auto& activePickResult = pickResultOverride ? *pickResultOverride : pickResult();
  const auto hits = activePickResult.all(type(mdl::nodeHitType()));
  if (!hits.empty())
  {
    auto* newGroup = mdl::findOutermostClosedGroup(mdl::hitToNode(hits.front()));
    if (newGroup && canReparentNodes(nodes, newGroup))
    {
      return newGroup;
    }
  }
  return nullptr;
}

void MapViewBase::mergeSelectedGroups()
{
  auto& map = m_document.map();
  auto* newGroup = findGroupToMergeGroupsInto(map.selection());
  if (newGroup == nullptr)
  {
    return;
  }

  auto transaction = mdl::Transaction{map, "Merge Groups"};
  mergeSelectedGroupsWithGroup(map, newGroup);
  transaction.commit();
}

mdl::GroupNode* MapViewBase::findGroupToMergeGroupsInto(
  const mdl::Selection& selection, const mdl::PickResult* pickResultOverride) const
{
  using namespace mdl::HitFilters;

  if (!(selection.hasOnlyGroups() && selection.groups.size() >= 2))
  {
    return nullptr;
  }

  const auto& activePickResult = pickResultOverride ? *pickResultOverride : pickResult();
  const auto hits = activePickResult.all(type(mdl::nodeHitType()));
  if (!hits.empty())
  {
    if (auto* mergeTarget = findOutermostClosedGroup(mdl::hitToNode(hits.front())))
    {
      if (std::ranges::all_of(selection.nodes, [&](const auto* node) {
            return node == mergeTarget || canReparentNode(node, mergeTarget);
          }))
      {
        return mergeTarget;
      }
    }
  }

  return nullptr;
}

bool MapViewBase::canReparentNode(const mdl::Node* node, const mdl::Node* newParent) const
{
  return newParent != node && newParent != node->parent()
         && newParent->canAddChild(*node);
}

mdl::Node& MapViewBase::findNewParentEntityForNodes(
  const std::vector<mdl::Node*>& nodes, const mdl::PickResult* pickResultOverride) const
{
  using namespace mdl::HitFilters;

  const auto& map = m_document.map();
  const auto& activePickResult = pickResultOverride ? *pickResultOverride : pickResult();
  const auto& hit =
    activePickResult.first(type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
  if (auto* hitNode = mdl::hitToNode(hit))
  {
    if (auto* newParent = mdl::findContainingEntity(hitNode);
        newParent && newParent != &map.worldNode() && canReparentNodes(nodes, newParent))
    {
      return *newParent;
    }
  }

  return mdl::parentForNodes(map, nodes);
}

bool MapViewBase::canReparentNodes(
  const std::vector<mdl::Node*>& nodes, const mdl::Node* newParent) const
{
  return std::ranges::any_of(
    nodes, [&](const auto* node) { return canReparentNode(node, newParent); });
}

/**
 * Return the given nodes, but replace all entity brushes with the parent entity (with
 * duplicates removed).
 */
static std::vector<mdl::Node*> collectEntitiesForNodes(
  const std::vector<mdl::Node*>& selectedNodes, const mdl::WorldNode& worldNode)
{
  auto result = std::vector<mdl::Node*>{};
  const auto addNode = [&](auto&& thisLambda, auto& node) {
    if (node.entity() == &worldNode)
    {
      result.push_back(&node);
    }
    else
    {
      node.visitParent(thisLambda);
    }
  };

  mdl::Node::visitAll(
    selectedNodes,
    kdl::overload(
      [](mdl::WorldNode&) {},
      [](mdl::LayerNode&) {},
      [&](mdl::GroupNode& groupNode) { result.push_back(&groupNode); },
      [&](mdl::EntityNode& entityNode) { result.push_back(&entityNode); },
      [&](
        auto&& thisLambda, mdl::BrushNode& brushNode) { addNode(thisLambda, brushNode); },
      [&](auto&& thisLambda, mdl::PatchNode& patchNode) {
        addNode(thisLambda, patchNode);
      }));
  return kdl::vec_sort_and_remove_duplicates(std::move(result));
}

void MapViewBase::reparentNodes(
  const std::vector<mdl::Node*>& nodes, mdl::Node* newParent, const bool preserveEntities)
{
  if (newParent == nullptr)
  {
    return;
  }

  auto& map = m_document.map();
  const auto inputNodes =
    preserveEntities ? collectEntitiesForNodes(nodes, map.worldNode()) : nodes;

  const auto reparentableNodes = collectReparentableNodes(inputNodes, newParent);
  if (reparentableNodes.empty())
  {
    return;
  }

  const auto name = "Move "
                    + kdl::str_plural(reparentableNodes.size(), "Object", "Objects")
                    + " to " + newParent->name();

  auto transaction = mdl::Transaction{map, name};
  deselectAll(map);
  if (!mdl::reparentNodes(map, {{newParent, reparentableNodes}}))
  {
    transaction.cancel();
    return;
  }
  selectNodes(map, reparentableNodes);
  transaction.commit();
}

std::vector<mdl::Node*> MapViewBase::collectReparentableNodes(
  const std::vector<mdl::Node*>& nodes, const mdl::Node* newParent) const
{
  return nodes | std::views::filter([&](const auto* node) {
           return newParent != node && newParent != node->parent()
                  && !newParent->isDescendantOf(*node);
         })
         | kdl::ranges::to<std::vector>();
}

bool MapViewBase::canMergeGroups(const mdl::PickResult* pickResultOverride) const
{
  const auto& map = m_document.map();
  auto* mergeGroup = findGroupToMergeGroupsInto(map.selection(), pickResultOverride);
  return mergeGroup;
}

bool MapViewBase::canMakeSelectionStructural() const
{
  const auto& map = m_document.map();
  return mdl::canMakeStructural(map, map.selection().nodes);
}

} // namespace tb::ui

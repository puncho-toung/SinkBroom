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

#include <QAction>
#include <QDebug>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFocusEvent>
#include <QMimeData>
#include <QPointer>
#include <QShortcut>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QtGlobal>

#include "ui/MapViewBase.h"

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "gl/AttrString.h"
#include "gl/Camera.h"
#include "gl/FontDescriptor.h"
#include "gl/FontManager.h"
#include "gl/GlInterface.h"
#include "gl/GlManager.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityDefinition.h"
#include "mdl/EntityDefinitionManager.h"
#include "mdl/EntityNode.h"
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
#include "ui/DrawShapeTool.h"
#include "ui/EnableDisableTagCallback.h"
#include "ui/FlashSelectionAnimation.h"
#include "ui/MapDocument.h"
#include "ui/MapViewActivationTracker.h"
#include "ui/MapViewToolBox.h"
#include "ui/MapWindow.h"
#include "ui/MaterialAssemblerWidget.h"
#include "ui/PatchCollision.h"
#include "ui/QKeySequenceUtils.h"
#include "ui/QPathUtils.h"
#include "ui/RotateTool.h"
#include "ui/SculptPaintTool.h"
#include "ui/SignalDelayer.h"

#include "kd/contracts.h"
#include "kd/overload.h"
#include "kd/path_utils.h"
#include "kd/ranges/to.h"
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
  setPref(Preferences::EntityLinkMode, Preferences::EntityLinkModeAll);
}

void MapViewBase::showTransitivelySelectedEntityLinks()
{
  setPref(Preferences::EntityLinkMode, Preferences::EntityLinkModeTransitive);
}

void MapViewBase::showDirectlySelectedEntityLinks()
{
  setPref(Preferences::EntityLinkMode, Preferences::EntityLinkModeDirect);
}

void MapViewBase::hideAllEntityLinks()
{
  setPref(Preferences::EntityLinkMode, Preferences::EntityLinkModeNone);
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

  if (compositeLitBackdrop(renderContext))
  {
    renderContext.setLitCompositeMode(true);
  }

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

bool MapViewBase::compositeLitBackdrop(render::RenderContext&)
{
  return false;
}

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
    update();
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
  update();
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
  update();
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
  update();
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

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

#include "ui/AssembleBrushTool.h"

#include "base/Error.h" // IWYU pragma: keep
#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/Polyhedron3.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "kd/ranges/to.h"
#include "kd/result.h"
#include "kd/vector_utils.h"

#include <ranges>

namespace tb::ui
{

AssembleBrushTool::AssembleBrushTool(MapDocument& document)
  : CreateBrushesToolBase{false, document}
  , m_extensionManager{document}
  , m_polyhedron{std::make_unique<mdl::Polyhedron3>()}
{
  m_notifierConnection += m_extensionManager.applyParametersNotifier.connect([this]() {
    applyShapeToSelection();
  });
  m_notifierConnection +=
    m_extensionManager.parameters().parametersDidChangeNotifier.connect([this]() {
      if (m_pendingShapeVolume)
      {
        updateShapePreview(m_pendingShapeVolume->currentBounds);
        refreshViews();
      }
    });
}

MapDocument& AssembleBrushTool::document()
{
  return m_document;
}

const MapDocument& AssembleBrushTool::document() const
{
  return m_document;
}

std::optional<DrawShapeToolExtensionKind> AssembleBrushTool::shapeKind() const
{
  return m_shapeKind;
}

void AssembleBrushTool::setShapeKind(const std::optional<DrawShapeToolExtensionKind> kind)
{
  if (m_shapeKind == kind)
  {
    return;
  }

  m_shapeKind = kind;
  m_pendingShapeVolume.reset();
  static_cast<void>(m_extensionManager.takeLastWarning());
  if (m_shapeKind)
  {
    m_extensionManager.setCurrentExtensionIndex(static_cast<size_t>(*m_shapeKind));
  }
  clearHistory();
  update(mdl::Polyhedron3{});
  modeDidChangeNotifier();
  refreshViews();
}

DrawShapeToolExtensionManager& AssembleBrushTool::extensionManager()
{
  return m_extensionManager;
}

const DrawShapeToolExtensionManager& AssembleBrushTool::extensionManager() const
{
  return m_extensionManager;
}

void AssembleBrushTool::updateShapePreview(const vm::bbox3d& bounds)
{
  m_extensionManager.createBrushes(bounds) | kdl::transform([&](auto brushes) {
    updateBrushes(
      brushes | std::views::transform([](auto brush) {
        return std::make_unique<mdl::BrushNode>(std::move(brush));
      })
      | kdl::ranges::to<std::vector>());
  }) | kdl::transform_error([&](auto e) {
    clearBrushes();
    m_document.logger().error() << "Could not update shape brushes: " << e;
  });
}

bool AssembleBrushTool::hasPendingShapeVolume() const
{
  return m_pendingShapeVolume.has_value();
}

const std::optional<ShapeVolumeDraft>& AssembleBrushTool::pendingShapeVolume() const
{
  return m_pendingShapeVolume;
}

void AssembleBrushTool::beginShapeVolumeExtrusion(ShapeVolumeDraft draft)
{
  m_pendingShapeVolume = std::move(draft);
  {
    auto dragDir = m_extensionManager.parameters().stairDragDirection();
    const auto axis = m_pendingShapeVolume->extrusionAxis;
    dragDir[axis] =
      m_pendingShapeVolume->currentBounds.center()[axis] >= m_pendingShapeVolume->baseCoord
        ? 1.0
        : 0.0;
    m_extensionManager.parameters().setStairDragDirection(dragDir);
  }
  updateShapePreview(m_pendingShapeVolume->currentBounds);
  refreshViews();
}

bool AssembleBrushTool::updateShapeVolumeExtrusion(
  const InputState& inputState, const bool forceTrack)
{
  if (!m_pendingShapeVolume)
  {
    return false;
  }
  if (!updateShapeVolumeDraftFromInput(
        *m_pendingShapeVolume,
        inputState,
        grid(),
        m_document.map().worldBounds(),
        forceTrack))
  {
    return false;
  }
  {
    auto dragDir = m_extensionManager.parameters().stairDragDirection();
    const auto axis = m_pendingShapeVolume->extrusionAxis;
    dragDir[axis] =
      m_pendingShapeVolume->currentBounds.center()[axis] >= m_pendingShapeVolume->baseCoord
        ? 1.0
        : 0.0;
    m_extensionManager.parameters().setStairDragDirection(dragDir);
  }
  updateShapePreview(m_pendingShapeVolume->currentBounds);
  refreshViews();
  return true;
}

bool AssembleBrushTool::commitPendingShapeVolume()
{
  if (!m_pendingShapeVolume)
  {
    return false;
  }
  const auto bounds = m_pendingShapeVolume->currentBounds;
  m_pendingShapeVolume.reset();
  if (!hasBrushes())
  {
    updateShapePreview(bounds);
  }
  createBrushes(groupNameForCreatedBrushes());
  logPendingExtensionWarning();
  return true;
}

bool AssembleBrushTool::cancelPendingShapeVolume()
{
  if (!m_pendingShapeVolume)
  {
    return false;
  }
  m_pendingShapeVolume.reset();
  static_cast<void>(m_extensionManager.takeLastWarning());
  clearBrushes();
  refreshViews();
  return true;
}

void AssembleBrushTool::handleShapeVolumeMouseDown(const InputState& inputState)
{
  if (m_pendingShapeVolume)
  {
    noteShapeVolumeMouseDown(*m_pendingShapeVolume, inputState);
  }
}

bool AssembleBrushTool::handleShapeVolumeMouseUp(const InputState& inputState)
{
  if (m_pendingShapeVolume && consumeShapeVolumeMouseUp(*m_pendingShapeVolume, inputState))
  {
    return commitPendingShapeVolume();
  }
  return false;
}

bool AssembleBrushTool::handleShapeVolumeMouseClick(const InputState& inputState)
{
  if (!m_pendingShapeVolume)
  {
    return false;
  }
  if (inputState.mouseButtonsDown(MouseButtons::Left))
  {
    if (canCommitShapeVolumeOnClick(*m_pendingShapeVolume, inputState))
    {
      commitPendingShapeVolume();
    }
    return true;
  }
  if (inputState.mouseButtonsDown(MouseButtons::Right))
  {
    cancelPendingShapeVolume();
    return true;
  }
  return false;
}

bool AssembleBrushTool::handleShapeVolumeMouseDoubleClick(const InputState& inputState)
{
  return handleShapeVolumeMouseClick(inputState);
}

bool AssembleBrushTool::canStartShapeVolumeDrag() const
{
  return m_pendingShapeVolume.has_value() && m_pendingShapeVolume->stage1Released;
}

std::string AssembleBrushTool::currentShapeName() const
{
  return m_shapeKind ? m_extensionManager.currentExtension().name() : "Brush";
}

std::optional<std::string> AssembleBrushTool::groupNameForCreatedBrushes() const
{
  return m_shapeKind && pref(Preferences::GroupBrushesCreatedByShapeTool)
           ? std::optional{m_extensionManager.currentExtension().name()}
           : std::nullopt;
}

bool AssembleBrushTool::applyShapeToSelection()
{
  auto& map = m_document.map();
  if (!map.selection().hasNodes())
  {
    return false;
  }

  const auto selectionBounds = map.selectionBounds();
  if (!selectionBounds)
  {
    return false;
  }

  m_extensionManager.setCurrentExtensionIndex(
    static_cast<size_t>(m_shapeKind.value_or(DrawShapeToolExtensionKind::Cuboid)));

  bool ok = false;
  m_extensionManager.createBrushes(*selectionBounds)
    | kdl::transform([](auto brushes) {
        return brushes | std::views::transform([](auto brush) {
                 return std::make_unique<mdl::BrushNode>(std::move(brush));
               })
               | kdl::ranges::to<std::vector>();
      })
    | kdl::transform([&](auto brushNodes) {
        if (brushNodes.empty())
        {
          logPendingExtensionWarning();
          return;
        }
        auto transaction = mdl::Transaction{map, "Apply Brush Shape"};
        mdl::removeSelectedNodes(map);
        const auto addedNodes = mdl::addNodes(
          map,
          {{&mdl::parentForNodes(map),
            brushNodes | std::views::transform([](auto& node) {
              return static_cast<mdl::Node*>(node.release());
            }) | kdl::ranges::to<std::vector>()}});
        mdl::selectNodes(map, addedNodes);
        if (pref(Preferences::GroupBrushesCreatedByShapeTool) && addedNodes.size() > 1u)
        {
          mdl::groupSelectedNodes(map, m_extensionManager.currentExtension().name());
        }
        ok = transaction.commit();
        logPendingExtensionWarning();
      })
    | kdl::transform_error([&](auto e) {
        m_document.logger().error() << "Could not apply brush shape: " << e;
      });

  if (ok)
  {
    refreshViews();
  }
  return ok;
}

const mdl::Polyhedron3& AssembleBrushTool::polyhedron() const
{
  return *m_polyhedron;
}

void AssembleBrushTool::update(const mdl::Polyhedron3& polyhedron)
{
  *m_polyhedron = polyhedron;
  if (m_polyhedron->closed())
  {
    const auto builder = mdl::BrushBuilder{
      m_document.map().worldNode().mapFormat(),
      m_document.map().worldBounds(),
      m_document.map().gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
      m_document.map().gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

    builder.createBrush(*m_polyhedron, m_document.map().currentMaterialName())
      | kdl::transform([&](auto b) {
          updateBrushes(kdl::vec_from(std::make_unique<mdl::BrushNode>(std::move(b))));
        })
      | kdl::transform_error([&](auto e) {
          clearBrushes();
          m_document.logger().error() << "Could not update brush: " << e.msg;
        });
  }
  else
  {
    clearBrushes();
  }
}

void AssembleBrushTool::commitPolyhedronChange(
  const mdl::Polyhedron3& previousPolyhedron,
  const mdl::Polyhedron3& newPolyhedron,
  std::string actionName)
{
  update(newPolyhedron);
  if (previousPolyhedron == newPolyhedron)
  {
    return;
  }

  m_undoStack.push_back(HistoryEntry{std::move(actionName), previousPolyhedron});
  m_redoStack.clear();
  refreshViews();
  undoStateDidChangeNotifier();
}

bool AssembleBrushTool::canUndo() const
{
  return !m_undoStack.empty();
}

bool AssembleBrushTool::canRedo() const
{
  return !m_redoStack.empty();
}

const std::string* AssembleBrushTool::undoName() const
{
  return m_undoStack.empty() ? nullptr : &m_undoStack.back().name;
}

const std::string* AssembleBrushTool::redoName() const
{
  return m_redoStack.empty() ? nullptr : &m_redoStack.back().name;
}

bool AssembleBrushTool::undo()
{
  if (m_undoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_undoStack.back());
  m_undoStack.pop_back();
  m_redoStack.push_back(HistoryEntry{entry.name, *m_polyhedron});

  update(entry.polyhedron);
  refreshViews();
  undoStateDidChangeNotifier();
  return true;
}

bool AssembleBrushTool::redo()
{
  if (m_redoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_redoStack.back());
  m_redoStack.pop_back();
  m_undoStack.push_back(HistoryEntry{entry.name, *m_polyhedron});

  update(entry.polyhedron);
  refreshViews();
  undoStateDidChangeNotifier();
  return true;
}

void AssembleBrushTool::clearHistory()
{
  const bool hadHistory = !m_undoStack.empty() || !m_redoStack.empty();
  m_undoStack.clear();
  m_redoStack.clear();
  if (hadHistory)
  {
    undoStateDidChangeNotifier();
  }
}

void AssembleBrushTool::clearRedoHistory()
{
  if (!m_redoStack.empty())
  {
    m_redoStack.clear();
    undoStateDidChangeNotifier();
  }
}

bool AssembleBrushTool::doActivate()
{
  m_pendingShapeVolume.reset();
  clearHistory();
  update(mdl::Polyhedron3{});
  return true;
}

bool AssembleBrushTool::doDeactivate()
{
  m_pendingShapeVolume.reset();
  static_cast<void>(m_extensionManager.takeLastWarning());
  clearHistory();
  update(mdl::Polyhedron3{});
  return true;
}

void AssembleBrushTool::doBrushesWereCreated()
{
  if (m_shapeKind)
  {
    logPendingExtensionWarning();
  }
  m_pendingShapeVolume.reset();
  clearHistory();
  update(mdl::Polyhedron3{});
}

void AssembleBrushTool::logPendingExtensionWarning()
{
  if (const auto warning = m_extensionManager.takeLastWarning(); !warning.empty())
  {
    m_document.logger().warn() << warning;
  }
}

} // namespace tb::ui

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

#include "ui/DrawShapeTool.h"

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "mdl/Brush.h" // IWYU pragma: keep
#include "mdl/BrushNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/Transaction.h"
#include "prefs/Preferences.h"
#include "ui/DrawShapeToolExtensionManager.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "kd/ranges/to.h"
#include "kd/result.h"

#include <ranges>

namespace tb::ui
{

DrawShapeTool::DrawShapeTool(MapDocument& document)
  : CreateBrushesToolBase{true, document}
  , m_extensionManager{document}
{
  m_notifierConnection += m_extensionManager.applyParametersNotifier.connect([&]() {
    auto& map = m_document.map();
    if (const auto bounds = map.selectionBounds())
    {
      update(*bounds);
      if (!hasBrushes())
      {
        logPendingExtensionWarning();
        return;
      }
      auto transaction = mdl::Transaction{map, "Apply shape parameters"};
      mdl::removeSelectedNodes(map);
      createBrushes(groupNameForCreatedBrushes());
      logPendingExtensionWarning();
      transaction.commit();
    }
  });
  m_notifierConnection +=
    m_extensionManager.parameters().parametersDidChangeNotifier.connect([this]() {
      if (m_pendingShapeVolume)
      {
        update(m_pendingShapeVolume->currentBounds);
        refreshViews();
      }
    });
  m_notifierConnection +=
    m_extensionManager.currentExtensionDidChangeNotifier.connect([this](size_t) {
      if (m_pendingShapeVolume)
      {
        cancelPendingShapeVolume();
      }
    });
}

void DrawShapeTool::update(const vm::bbox3d& bounds)
{
  m_extensionManager.createBrushes(bounds) | kdl::transform([&](auto brushes) {
    updateBrushes(
      brushes | std::views::transform([](auto brush) {
        return std::make_unique<mdl::BrushNode>(std::move(brush));
      })
      | kdl::ranges::to<std::vector>());
  }) | kdl::transform_error([&](auto e) {
    clearBrushes();
    m_document.logger().error() << "Could not update brushes: " << e;
  });
}

bool DrawShapeTool::hasPendingShapeVolume() const
{
  return m_pendingShapeVolume.has_value();
}

const std::optional<ShapeVolumeDraft>& DrawShapeTool::pendingShapeVolume() const
{
  return m_pendingShapeVolume;
}

void DrawShapeTool::beginShapeVolumeExtrusion(ShapeVolumeDraft draft)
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
  update(m_pendingShapeVolume->currentBounds);
  refreshViews();
  pendingShapeVolumeDidChangeNotifier();
}

bool DrawShapeTool::updateShapeVolumeExtrusion(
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
  update(m_pendingShapeVolume->currentBounds);
  refreshViews();
  return true;
}

bool DrawShapeTool::commitPendingShapeVolume()
{
  if (!m_pendingShapeVolume)
  {
    return false;
  }
  const auto bounds = m_pendingShapeVolume->currentBounds;
  m_pendingShapeVolume.reset();
  if (!hasBrushes())
  {
    update(bounds);
  }
  createBrushes(groupNameForCreatedBrushes());
  logPendingExtensionWarning();
  pendingShapeVolumeDidChangeNotifier();
  return true;
}

bool DrawShapeTool::cancelPendingShapeVolume()
{
  if (!m_pendingShapeVolume)
  {
    return false;
  }
  m_pendingShapeVolume.reset();
  static_cast<void>(m_extensionManager.takeLastWarning());
  clearBrushes();
  refreshViews();
  pendingShapeVolumeDidChangeNotifier();
  return true;
}

void DrawShapeTool::handleShapeVolumeMouseDown(const InputState& inputState)
{
  if (m_pendingShapeVolume)
  {
    noteShapeVolumeMouseDown(*m_pendingShapeVolume, inputState);
  }
}

bool DrawShapeTool::handleShapeVolumeMouseUp(const InputState& inputState)
{
  if (m_pendingShapeVolume && consumeShapeVolumeMouseUp(*m_pendingShapeVolume, inputState))
  {
    return commitPendingShapeVolume();
  }
  return false;
}

bool DrawShapeTool::handleShapeVolumeMouseClick(const InputState& inputState)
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

bool DrawShapeTool::handleShapeVolumeMouseDoubleClick(const InputState& inputState)
{
  return handleShapeVolumeMouseClick(inputState);
}

bool DrawShapeTool::canStartShapeVolumeDrag() const
{
  return m_pendingShapeVolume.has_value() && m_pendingShapeVolume->stage1Released;
}

DrawShapeToolExtensionManager& DrawShapeTool::extensionManager()
{
  return m_extensionManager;
}

DrawShapeToolExtensionKind DrawShapeTool::currentExtensionKind() const
{
  const auto idx = m_extensionManager.currentExtensionIndex();
  return idx < DrawShapeToolExtensionKinds.size()
           ? DrawShapeToolExtensionKinds[idx]
           : DrawShapeToolExtensionKind::Cuboid;
}

bool DrawShapeTool::doDeactivate()
{
  cancelPendingShapeVolume();
  static_cast<void>(m_extensionManager.takeLastWarning());
  clearBrushes();
  return true;
}

void DrawShapeTool::doBrushesWereCreated()
{
  logPendingExtensionWarning();
  if (m_pendingShapeVolume.has_value())
  {
    m_pendingShapeVolume.reset();
    pendingShapeVolumeDidChangeNotifier();
  }
}

void DrawShapeTool::logPendingExtensionWarning()
{
  if (const auto warning = m_extensionManager.takeLastWarning(); !warning.empty())
  {
    m_document.logger().warn() << warning;
  }
}

std::optional<std::string> DrawShapeTool::groupNameForCreatedBrushes() const
{
  return pref(Preferences::GroupBrushesCreatedByShapeTool)
           ? std::optional{m_extensionManager.currentExtension().name()}
           : std::nullopt;
}

void DrawShapeTool::applyExtensionParameters()
{
  auto& map = m_document.map();
  if (const auto& selectionBounds = map.selectionBounds())
  {
    m_extensionManager.createBrushes(*selectionBounds) | kdl::transform([](auto brushes) {
      return brushes | std::views::transform([](auto brush) {
               return std::make_unique<mdl::BrushNode>(std::move(brush));
             })
             | kdl::ranges::to<std::vector>();
    }) | kdl::transform([&](auto brushNodes) {
      if (brushNodes.empty())
      {
        logPendingExtensionWarning();
        return;
      }
      auto transaction = mdl::Transaction{map, "Update Brushes"};

      removeSelectedNodes(map);
      const auto addedNodes = addNodes(
        map,
        {
          {&parentForNodes(map), brushNodes | std::views::transform([](auto& node) {
                                   return static_cast<mdl::Node*>(node.release());
                                 }) | kdl::ranges::to<std::vector>()},
        });
      selectNodes(map, addedNodes);

      transaction.commit();
      logPendingExtensionWarning();
    }) | kdl::transform_error([&](auto e) {
      m_document.logger().error() << "Could not update brushes: " << e;
    });
  }
}

} // namespace tb::ui

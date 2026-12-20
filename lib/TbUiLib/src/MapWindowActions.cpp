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

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDockWidget>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QToolBar>

#include "ui/MapWindow.h"
#include "MapWindow_local.h"

#include "base/PreferenceManager.h"
#include "gl/PerspectiveCamera.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityNodeBase.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Brushes.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/Map_NodeVisibility.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Patches.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/PatchNode.h"
#include "mdl/Transaction.h"
#include "mdl/UvWrap.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/AasPanel.h"
#include "ui/AppController.h"
#include "ui/EdgeTool.h"
#include "ui/FaceInspector.h"
#include "ui/FaceTool.h"
#include "ui/MapDocument.h"
#include "ui/MapView2D.h"
#include "ui/MapView3D.h"
#include "ui/MapViewBase.h"
#include "ui/MapViewToolBox.h"
#include "ui/PatchCollision.h"
#include "ui/QVecUtils.h"
#include "ui/ReplaceMaterialDialog.h"
#include "ui/SidebarManager.h"
#include "ui/SidebarPanel.h"
#include "ui/SignalDelayer.h"
#include "ui/SwitchableMapViewContainer.h"
#include "ui/ToolSidebar.h"
#include "ui/VertexTool.h"
#include "ui/ViewUtils.h"

#include "kd/contracts.h"
#include "kd/ranges/to.h"
#include "kd/string_format.h"
#include "kd/vector_utils.h"

#include "vm/vec.h"
#include "vm/vec_io.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <optional>
#include <ranges>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tb::ui
{
using namespace map_window_detail;

void MapWindow::bindEvents()
{
  connect(m_autosaveTimer, &QTimer::timeout, this, &MapWindow::triggerAutosave);
  connect(qApp, &QApplication::focusChanged, this, &MapWindow::focusChange);
  connect(
    m_gridChoice,
    QOverload<int>::of(&QComboBox::activated),
    this,
    [this](const int index) { setGridSize(index + mdl::Grid::MinSize); });
  connect(QApplication::clipboard(), &QClipboard::dataChanged, this, [this]() {
    // update the "Paste" menu items
    this->updateActionState();
  });
  connect(
    m_toolBar.data(),
    &QToolBar::visibilityChanged,
    this,
    [this](const bool /* visible */) {
      // update the "Toggle Toolbar" menu item
      this->updateActionState();
    });
  connect(
    m_toolSidebar.data(),
    &QToolBar::visibilityChanged,
    this,
    [this](const bool /* visible */) {
      // update the "Toggle Tool Sidebar" menu item
      this->updateActionState();
    });
  auto groupedPanelIds = inspectorPanelIds();
  std::ranges::copy(infoPanelIds(), std::back_inserter(groupedPanelIds));
  for (const auto& panelId : groupedPanelIds)
  {
    // update the "Toggle Inspector" and "Toggle Info Panel" menu items when a dock is
    // closed from its title bar, its tool sidebar button or View > Sidebar
    connect(
      sidebarDock(*m_sidebarManager, panelId),
      &QDockWidget::visibilityChanged,
      this,
      &MapWindow::updateActionStateDelayed);
  }

  connect(
    m_updateTitleSignalDelayer,
    &SignalDelayer::processSignal,
    this,
    &MapWindow::updateTitle);
  connect(
    m_updateActionStateSignalDelayer,
    &SignalDelayer::processSignal,
    this,
    &MapWindow::updateActionState);
  connect(
    m_updateStatusBarSignalDelayer,
    &SignalDelayer::processSignal,
    this,
    &MapWindow::updateStatusBar);
}

void MapWindow::selectAll()
{
  if (canSelect())
  {
    selectAllNodes(m_document->map());
  }
}

void MapWindow::selectSiblings()
{
  if (canSelectSiblings())
  {
    selectSiblingNodes(m_document->map());
  }
}

void MapWindow::selectTouching()
{
  if (canSelectByBrush())
  {
    const auto& map = m_document->map();
    const auto isLarge = map.selection().allBrushes().size() > 4096u
                         || map.worldNode().nodeTree().size() > 16384u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    selectTouchingNodes(m_document->map(), true);
  }
}

void MapWindow::selectInside()
{
  if (canSelectByBrush())
  {
    const auto& map = m_document->map();
    const auto isLarge = map.selection().allBrushes().size() > 4096u
                         || map.worldNode().nodeTree().size() > 16384u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    selectContainedNodes(m_document->map(), true);
  }
}

void MapWindow::selectTall()
{
  if (canSelectTall())
  {
    const auto& map = m_document->map();
    const auto isLarge = map.selection().allBrushes().size() > 4096u
                         || map.worldNode().nodeTree().size() > 16384u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    m_mapView->selectTall();
  }
}

void MapWindow::selectByLineNumber()
{
  if (canSelect())
  {
    const auto string = QInputDialog::getText(
      this,
      "Select by Line Numbers",
      "Enter a comma- or space separated list of line numbers.");
    if (!string.isEmpty())
    {
      auto positions = std::vector<size_t>{};
      for (const auto& token : string.split(QRegularExpression{"[, ]"}))
      {
        auto ok = false;
        const auto position = token.toLong(&ok);
        if (ok && position > 0)
        {
          positions.push_back(static_cast<size_t>(position));
        }
      }

      selectNodesWithFilePosition(m_document->map(), positions);
    }
  }
}

void MapWindow::selectInverse()
{
  if (canSelectInverse())
  {
    invertNodeSelection(m_document->map());
  }
}

void MapWindow::selectNone()
{
  if (canDeselect())
  {
    auto& map = m_document->map();
    deselectAll(map);
  }
}

bool MapWindow::canSelect() const
{
  return canChangeSelection();
}

bool MapWindow::canSelectSiblings() const
{
  auto& map = m_document->map();
  return canChangeSelection() && map.selection().hasNodes();
}

bool MapWindow::canSelectByBrush() const
{
  auto& map = m_document->map();
  return canChangeSelection() && map.selection().hasOnlyBrushes();
}

bool MapWindow::canSelectTall() const
{
  auto& map = m_document->map();
  return canChangeSelection() && map.selection().hasOnlyBrushes()
         && m_mapView->canSelectTall();
}

bool MapWindow::canDeselect() const
{
  auto& map = m_document->map();
  return canChangeSelection() && map.selection().hasNodes();
}

bool MapWindow::canChangeSelection() const
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return false;
  }

  auto& map = m_document->map();
  return map.editorContext().canChangeSelection();
}

bool MapWindow::canSelectInverse() const
{
  return canChangeSelection();
}

void MapWindow::groupSelectedObjects()
{
  flushPendingClipSelectionSwap();
  if (canGroupSelectedObjects())
  {
    const auto name = queryGroupName(this, "Unnamed");
    if (!name.empty())
    {
      groupSelectedNodes(m_document->map(), name);
    }
  }
}

bool MapWindow::canGroupSelectedObjects() const
{
  auto& map = m_document->map();
  return map.selection().hasNodes() && !m_mapView->toolBox().dragging()
         && !m_mapView->toolBox().anyNodeHandleToolActive();
}

void MapWindow::ungroupSelectedObjects()
{
  flushPendingClipSelectionSwap();
  if (canUngroupSelectedObjects())
  {
    ungroupSelectedNodes(m_document->map());
  }
}

bool MapWindow::canUngroupSelectedObjects() const
{
  auto& map = m_document->map();
  return map.selection().hasGroups() && !m_mapView->toolBox().dragging()
         && !m_mapView->toolBox().anyNodeHandleToolActive();
}

void MapWindow::renameSelectedGroups()
{
  if (canRenameSelectedGroups())
  {
    auto& map = m_document->map();
    contract_assert(map.selection().hasOnlyGroups());

    const auto suggestion = map.selection().groups.front()->name();
    const auto name = queryGroupName(this, suggestion);
    if (!name.empty())
    {
      mdl::renameSelectedGroups(map, name);
    }
  }
}

bool MapWindow::canRenameSelectedGroups() const
{
  auto& map = m_document->map();
  return map.selection().hasOnlyGroups();
}

void MapWindow::replaceMaterial()
{
  auto dialog = ReplaceMaterialDialog{m_appController, document(), this};
  dialog.exec();
}

void MapWindow::moveSelectedObjects()
{
  flushPendingClipSelectionSwap();
  auto ok = false;
  const auto str = QInputDialog::getText(
    this,
    "Move Objects",
    "Enter coordinates: X Y Z",
    QLineEdit::Normal,
    toString(vm::vec3d{}),
    &ok);
  if (ok)
  {
    if (const auto offset = parse<double, 3>(str))
    {
      auto& map = m_document->map();
      const auto allowCompact =
        map.selection().allBrushes().size()
        > static_cast<size_t>(pref(Preferences::PictureDragThreshold));
      const auto busy = MapDocument::ScopedBusy{*m_document, allowCompact};
      translateSelection(map, *offset, allowCompact);
    }
    else
    {
      QMessageBox::warning(this, "Error", tr("Invalid coordinates: '%1'").arg(str));
    }
  }
}

bool MapWindow::canMoveSelectedObjects() const
{
  auto& map = m_document->map();
  return map.selection().hasNodes() && !m_mapView->toolBox().dragging()
         && !m_mapView->toolBox().anyNodeHandleToolActive();
}

void MapWindow::csgConvexMerge()
{
  if (canDoCsgConvexMerge())
  {
    auto& toolBox = m_mapView->toolBox();

    if (
      toolBox.vertexToolActive() && !toolBox.dragging()
      && toolBox.vertexTool().canMergeSelection())
    {
      toolBox.vertexTool().mergeSelection();
    }
    else if (toolBox.vertexToolActive() && toolBox.vertexTool().canDoCsgConvexMerge())
    {
      toolBox.vertexTool().csgConvexMerge();
    }
    else if (toolBox.edgeToolActive() && toolBox.edgeTool().canDoCsgConvexMerge())
    {
      toolBox.edgeTool().csgConvexMerge();
    }
    else if (toolBox.faceToolActive() && toolBox.faceTool().canDoCsgConvexMerge())
    {
      toolBox.faceTool().csgConvexMerge();
    }
    else
    {
      const auto isLarge = (m_document->map().selection().allBrushes().size()
                            + m_document->map().selection().allPatches().size())
                           > 4096u;
      const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
      mdl::csgConvexMerge(m_document->map());
    }
  }
}

bool MapWindow::canDoCsgConvexMerge() const
{
  if (!m_mapView || m_mapView->toolBox().dragging())
  {
    return false;
  }

  const auto& toolBox = m_mapView->toolBox();
  if (toolBox.dragging())
  {
    return false;
  }
  const auto& map = m_document->map();
  const auto& selection = map.selection();

  return (selection.hasBrushFaces() && selection.brushFaces.size() > 1)
         || (selection.hasOnlyBrushes() && selection.brushes.size() > 1)
         || (selection.hasOnlyPatches() && selection.patches.size() > 1)
         || (!selection.hasNodes() && selection.brushFaces.empty()
             && selection.patchFaces.size() > 1)
         || (toolBox.vertexToolActive() && toolBox.vertexTool().canMergeSelection())
         || (toolBox.vertexToolActive() && toolBox.vertexTool().canDoCsgConvexMerge())
         || (toolBox.edgeToolActive() && toolBox.edgeTool().canDoCsgConvexMerge())
         || (toolBox.faceToolActive() && toolBox.faceTool().canDoCsgConvexMerge());
}

void MapWindow::csgSubtract()
{
  if (canDoCsgSubtract())
  {
    const auto isLarge = m_document->map().selection().allBrushes().size() > 4096u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    mdl::csgSubtract(m_document->map());
  }
}

bool MapWindow::canDoCsgSubtract() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return selection.hasOnlyBrushes() && !selection.brushes.empty();
}

void MapWindow::csgHollow()
{
  if (canDoCsgHollow())
  {
    const auto isLarge = m_document->map().selection().allBrushes().size() > 4096u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    mdl::csgHollow(m_document->map());
  }
}

bool MapWindow::canDoCsgHollow() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return selection.hasOnlyBrushes() && !selection.brushes.empty();
}

void MapWindow::csgIntersect()
{
  if (canDoCsgIntersect())
  {
    const auto isLarge = m_document->map().selection().allBrushes().size() > 4096u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    mdl::csgIntersect(m_document->map());
  }
}

bool MapWindow::canDoCsgIntersect() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return selection.hasOnlyBrushes() && selection.brushes.size() > 1;
}

void MapWindow::snapVerticesToInteger()
{
  if (canSnapVertices())
  {
    auto& map = m_document->map();
    snapVertices(map, 1u);
  }
}

void MapWindow::snapVerticesToGrid()
{
  if (canSnapVertices())
  {
    auto& map = m_document->map();
    snapVertices(map, map.grid().actualSize());
  }
}

bool MapWindow::canSnapVertices() const
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return false;
  }

  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return !selection.allBrushes().empty() || !selection.allPatches().empty();
}

void MapWindow::safeSnapVerticesToInteger()
{
  safeSnapVertices(1.0);
}

void MapWindow::safeSnapVerticesToGrid()
{
  safeSnapVertices(m_document->map().grid().actualSize());
}

void MapWindow::safeSnapVertices(const double snapTo)
{
  if (!canSnapVertices())
  {
    return;
  }

  auto& map = m_document->map();
  if (map.selection().allBrushes().empty())
  {
    snapVertices(map, snapTo);
    return;
  }
  const auto report = mdl::safeSnapVertices(map, snapTo);
  if (!report.error.empty())
  {
    QMessageBox::warning(
      this, "Safe Snap Vertices", QString::fromStdString(report.error), QMessageBox::Ok);
    return;
  }
  if (!report.refused())
  {
    return;
  }

  // Select the brushes that kept the snap from happening, so they can be fixed or left out.
  auto offenders = std::vector<mdl::Node*>{};
  auto seen = std::unordered_set<const mdl::BrushNode*>{};
  auto unselectable = size_t(0);
  for (const auto* brushes : {&report.refusedBrushes, &report.openedContactBrushes})
  {
    for (auto* brushNode : *brushes)
    {
      if (!seen.insert(brushNode).second)
      {
        continue;
      }
      if (map.editorContext().selectable(*brushNode))
      {
        offenders.push_back(brushNode);
      }
      else
      {
        ++unselectable;
      }
    }
  }
  if (!offenders.empty())
  {
    mdl::deselectAll(map);
    mdl::selectNodes(map, offenders);
  }

  auto text = fmt::format("Nothing was snapped to a grid of {}.\n\n", snapTo);
  if (!report.refusedBrushes.empty())
  {
    text += fmt::format(
      "{} of {} {} would change shape or cannot be checked (merging vertices: {}, "
      "changing faces: {}, becoming flat: {}, out of range: {}, inside linked groups: {}, "
      "unlike the stock snap: {}).\n",
      report.refusedBrushes.size(),
      report.brushCount,
      kdl::str_plural(report.brushCount, "brush", "brushes"),
      report.mergeCount,
      report.faceSetCount,
      report.flatCount,
      report.rangeCount,
      report.linkedCount,
      report.stockMismatchCount);
  }
  if (report.openedContactCount > 0)
  {
    text += fmt::format(
      "{} {} with other brushes (touching faces or sealing overlaps) would open.\n",
      report.openedContactCount,
      kdl::str_plural(report.openedContactCount, "contact", "contacts"));
  }
  if (!offenders.empty())
  {
    text += fmt::format(
      "\nThe {} {} now selected.",
      offenders.size(),
      kdl::str_plural(offenders.size(), "brush is", "brushes are"));
  }
  if (unselectable > 0)
  {
    text += fmt::format(
      "\n{} {} cannot be selected (inside a closed group or entity, hidden or locked).",
      unselectable,
      kdl::str_plural(unselectable, "brush", "brushes"));
  }
  if (offenders.empty())
  {
    text += "\nThe selection is unchanged.";
  }
  text +=
    "\n\nIf the selection ends inside connected brushes, such as part of a terrain, extend "
    "it or snap the whole terrain at once. Some checks (seals with other brushes, the stock "
    "snap's faces) run only once the others pass, so snapping again after a fix may list "
    "more.";
  QMessageBox::warning(
    this, "Safe Snap Vertices", QString::fromStdString(text), QMessageBox::Ok);
}

void MapWindow::chunkSelectionToGrid()
{
  if (!canChunkSelectionToGrid())
  {
    return;
  }

  auto& map = m_document->map();
  const auto report = mdl::chunkToGrid(map);
  const auto skipped =
    report.skippedNearCount + report.skippedVolumeCount + report.skippedFailedCount;
  if (report.committed && skipped == 0 && report.notOpaqueCount == 0)
  {
    return;
  }

  // Tell what was left out: a quiet log line is easy to miss on a large selection.
  auto text = report.committed
                ? fmt::format(
                    "Cut {} of {} {} into {} pieces.",
                    report.chunkedCount,
                    report.brushCount,
                    kdl::str_plural(report.brushCount, "brush", "brushes"),
                    report.pieceCount)
                : std::string{"No selected brush was cut."};
  if (report.notOpaqueCount > 0)
  {
    text += fmt::format(
      "\n{} {} left whole: a face's material is translucent, perforated or missing, so the "
      "faces between the pieces would be drawn.",
      report.notOpaqueCount,
      kdl::str_plural(report.notOpaqueCount, "brush was", "brushes were"));
  }
  if (skipped > 0)
  {
    text += fmt::format(
      "\nCuts left out: {} with a vertex within half a unit of the grid plane, {} that "
      "would leave a piece under one cubic unit, {} that failed.",
      report.skippedNearCount,
      report.skippedVolumeCount,
      report.skippedFailedCount);
  }
  QMessageBox::information(
    this, "Chunk Brushes to 512 Grid", QString::fromStdString(text), QMessageBox::Ok);
}

bool MapWindow::canChunkSelectionToGrid() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  return !map.selection().brushes.empty();
}

void MapWindow::convertSelectionToPatches()
{
  if (canConvertSelectionToPatches())
  {
    auto& map = m_document->map();
    mdl::convertSelectionToPatches(map, 3, 3);
  }
}

bool MapWindow::canConvertSelectionToPatches() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return mdl::hasPatchSupport(map.worldNode().mapFormat())
         && selection.hasAnyBrushFaces();
}

void MapWindow::convertAndMergeBrushesToPatches()
{
  if (canConvertAndMergeBrushesToPatches())
  {
    auto& map = m_document->map();
    mdl::convertAndMergeBrushesToPatches(map);
  }
}

bool MapWindow::canConvertAndMergeBrushesToPatches() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  return mdl::hasPatchSupport(map.worldNode().mapFormat())
         && !map.selection().allBrushes().empty();
}

void MapWindow::invertPatches()
{
  if (canInvertPatches())
  {
    auto& map = m_document->map();
    mdl::invertPatches(map);
  }
}

bool MapWindow::canInvertPatches() const
{
  const auto& map = m_document->map();
  return !map.selection().allPatches().empty();
}

void MapWindow::increasePatchSubdivisions()
{
  if (canAdjustPatchSubdivisions())
  {
    auto& map = m_document->map();
    mdl::adjustPatchSubdivisions(map, +1, ui::automaticPatchSubdivisions);
  }
}

void MapWindow::decreasePatchSubdivisions()
{
  if (canAdjustPatchSubdivisions())
  {
    auto& map = m_document->map();
    mdl::adjustPatchSubdivisions(map, -1, ui::automaticPatchSubdivisions);
  }
}

bool MapWindow::canAdjustPatchSubdivisions() const
{
  const auto& map = m_document->map();
  return !map.selection().allPatches().empty()
         && mdl::hasPatchSubdivisionSupport(map.worldNode().mapFormat());
}

void MapWindow::wrapUv(const mdl::UvWrapMode mode, const bool seamlessFit)
{
  if (canWrapUv())
  {
    auto& map = m_document->map();
    const bool wrapFaces =
      mdl::isParallelUvCoordSystem(map.worldNode().mapFormat())
      && map.selection().hasAnyBrushFaces();
    const bool wrapPatches = !map.selection().allPatches().empty();
    if (wrapFaces && wrapPatches)
    {
      auto transaction = mdl::Transaction{map, "Wrap UV"};
      mdl::wrapUv(map, mode, seamlessFit);
      mdl::wrapPatchUv(map, mode, seamlessFit);
      transaction.commit();
    }
    else if (wrapFaces)
    {
      mdl::wrapUv(map, mode, seamlessFit);
    }
    else if (wrapPatches)
    {
      mdl::wrapPatchUv(map, mode, seamlessFit);
    }
  }
}

bool MapWindow::canWrapUv() const
{
  const auto& map = m_document->map();
  return (mdl::isParallelUvCoordSystem(map.worldNode().mapFormat())
          && map.selection().hasAnyBrushFaces())
         || !map.selection().allPatches().empty();
}

void MapWindow::nextHotspotIsland()
{
  if (canCycleHotspotIsland())
  {
    mdl::cycleSelectedHotspotIsland(m_document->map(), 1);
  }
}

void MapWindow::previousHotspotIsland()
{
  if (canCycleHotspotIsland())
  {
    mdl::cycleSelectedHotspotIsland(m_document->map(), -1);
  }
}

void MapWindow::rerollHotspotIsland()
{
  if (canCycleHotspotIsland())
  {
    ++m_hotspotRerollSalt;
    mdl::rerollSelectedHotspotFaces(m_document->map(), m_hotspotRerollSalt);
  }
}

bool MapWindow::canCycleHotspotIsland() const
{
  return m_document != nullptr
         && (m_document->map().selection().hasAnyBrushFaces()
             || !m_document->map().selection().allPatches().empty());
}

void MapWindow::toggleAlignmentLock()
{
  togglePref(Preferences::AlignmentLock);
}

void MapWindow::toggleUvLock()
{
  togglePref(Preferences::UvLock);
}

void MapWindow::toggleShowGrid()
{
  auto& map = m_document->map();
  map.grid().toggleVisible();
}

void MapWindow::toggleSnapToGrid()
{
  auto& map = m_document->map();
  map.grid().toggleSnap();
}

void MapWindow::incGridSize()
{
  if (canIncGridSize())
  {
    auto& map = m_document->map();
    map.grid().incSize();
  }
}

bool MapWindow::canIncGridSize() const
{
  const auto& map = m_document->map();
  return map.grid().size() < mdl::Grid::MaxSize;
}

void MapWindow::decGridSize()
{
  if (canDecGridSize())
  {
    auto& map = m_document->map();
    map.grid().decSize();
  }
}

bool MapWindow::canDecGridSize() const
{
  const auto& map = m_document->map();
  return map.grid().size() > mdl::Grid::MinSize;
}

void MapWindow::setGridSize(const int size)
{
  auto& map = m_document->map();
  map.grid().setSize(size);
}

void MapWindow::moveCameraToNextPoint()
{
  if (canMoveCameraToNextPoint())
  {
    m_mapView->moveCameraToNextTracePoint();
  }
}

bool MapWindow::canMoveCameraToNextPoint() const
{
  return m_mapView->canMoveCameraToNextTracePoint();
}

void MapWindow::moveCameraToPreviousPoint()
{
  if (canMoveCameraToPreviousPoint())
  {
    m_mapView->moveCameraToPreviousTracePoint();
  }
}

bool MapWindow::canMoveCameraToPreviousPoint() const
{
  return m_mapView->canMoveCameraToPreviousTracePoint();
}

void MapWindow::moveCameraToNextAasProblem()
{
  if (auto* aasPanel = qobject_cast<AasPanel*>(m_sidebarManager->panel(AasPanel::PanelId)))
  {
    aasPanel->showNextProblem(1);
  }
}

void MapWindow::moveCameraToPreviousAasProblem()
{
  if (auto* aasPanel = qobject_cast<AasPanel*>(m_sidebarManager->panel(AasPanel::PanelId)))
  {
    aasPanel->showNextProblem(-1);
  }
}

bool MapWindow::canMoveCameraToAasProblem() const
{
  const auto* aasPanel =
    qobject_cast<const AasPanel*>(m_sidebarManager->panel(AasPanel::PanelId));
  return aasPanel && aasPanel->hasProblems();
}

void MapWindow::startAasAreaCommand(const AasAreaCommand command)
{
  if (auto* aasPanel = qobject_cast<AasPanel*>(m_sidebarManager->panel(AasPanel::PanelId)))
  {
    // the panel asks before it writes: show it
    showSidebarPanel(QString::fromLatin1(AasPanel::PanelId));
    aasPanel->startAreaCommand(command);
  }
}

bool MapWindow::canStartAasAreaCommand() const
{
  const auto* aasPanel =
    qobject_cast<const AasPanel*>(m_sidebarManager->panel(AasPanel::PanelId));
  return aasPanel && aasPanel->hasAreaSelection();
}

void MapWindow::reset2dCameras()
{
  if (auto* mapView2d = dynamic_cast<ui::MapView2D*>(currentMapViewBase()))
  {
    m_mapView->reset2dCameras(mapView2d->camera(), true);
  }
}

void MapWindow::terrainCreated()
{
  // from inside the new ground there is nothing to see
  const auto position = vm::vec3d{m_mapView->perspectiveCamera().position()};
  const auto candidates = m_document->map().worldNode().nodeTree().find_containers(position);
  if (std::ranges::any_of(candidates, [&](const auto* node) {
        const auto* brushNode = dynamic_cast<const mdl::BrushNode*>(node);
        return brushNode && brushNode->selected()
               && brushNode->brush().containsPoint(position);
      }))
  {
    focusCameraOnSelection();
  }
  // the next drag moves the new brushes
  m_mapView->activateAndFocus();
}

void MapWindow::focusCameraOnSelection()
{
  if (canFocusCamera())
  {
    m_mapView->focusCameraOnSelection(true);
  }
}

bool MapWindow::canFocusCamera() const
{
  auto& map = m_document->map();
  return map.selection().hasNodes();
}

void MapWindow::moveCameraToPosition()
{
  auto ok = false;
  const auto str = QInputDialog::getText(
    this,
    "Move Camera",
    "Enter a position (x y z) for the camera.",
    QLineEdit::Normal,
    toString(vm::vec3d{}),
    &ok);
  if (ok)
  {
    if (const auto position = parse<float, 3>(str))
    {
      m_mapView->moveCameraToPosition(*position, true);
    }
  }
}

void MapWindow::isolateSelection()
{
  if (canIsolateSelection())
  {
    isolateSelectedNodes(m_document->map());
  }
}

bool MapWindow::canIsolateSelection() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  return map.selection().hasNodes();
}

void MapWindow::hideSelection()
{
  if (canHideSelection())
  {
    hideSelectedNodes(m_document->map());
  }
}

bool MapWindow::canHideSelection() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  return map.selection().hasNodes();
}

void MapWindow::showAll()
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return;
  }

  showAllNodes(m_document->map());
}

namespace
{

const gl::Material* materialToReveal(const mdl::Map& map)
{
  const auto& selection = map.selection();

  const auto allBrushFaces = selection.allBrushFaces();
  const auto allPatches = selection.allPatches();
  if (allBrushFaces.empty() && allPatches.empty())
  {
    return nullptr;
  }

  const auto* firstMaterial =
    !allBrushFaces.empty() ? allBrushFaces.front().face().material()
                           : allPatches.front()->patch().material();
  if (!firstMaterial)
  {
    return nullptr;
  }

  const auto allFacesMatch = std::ranges::all_of(
    allBrushFaces,
    [&](const auto& face) { return face.face().material() == firstMaterial; });
  const auto allPatchesMatch = std::ranges::all_of(
    allPatches,
    [&](const auto* patchNode) { return patchNode->patch().material() == firstMaterial; });

  return (allFacesMatch && allPatchesMatch) ? firstMaterial : nullptr;
}

} // namespace

bool MapWindow::canRevealMaterial() const
{
  return materialToReveal(m_document->map()) != nullptr;
}

void MapWindow::revealMaterial()
{
  if (const auto* material = materialToReveal(m_document->map()))
  {
    revealMaterial(material);
  }
}

void MapWindow::revealMaterial(const gl::Material* material)
{
  showSidebarPanel(FaceInspector::PanelId);
  faceInspector()->revealMaterial(material);
}

void MapWindow::debugPrintVertices()
{
  const auto& selection = m_document->map().selection();
  if (selection.hasBrushFaces())
  {
    for (const auto& handle : selection.brushFaces)
    {
      auto str = std::stringstream{};
      str.precision(17);
      for (const auto* vertex : handle.face().vertices())
      {
        str << "(" << vertex->position() << ") ";
      }
      logger().info() << str.str();
    }
  }
  else if (selection.hasBrushes())
  {
    for (const auto* brushNode : selection.brushes)
    {
      const auto& brush = brushNode->brush();

      auto str = std::stringstream{};
      str.precision(17);
      for (const auto* vertex : brush.vertices())
      {
        str << vertex->position() << " ";
      }
      logger().info() << str.str();
    }
  }
}

void MapWindow::debugCreateBrush()
{
  auto ok = false;
  const auto str = QInputDialog::getText(
    this,
    "Create Brush",
    "Enter a list of at least 4 points (x y z) (x y z) ...",
    QLineEdit::Normal,
    "",
    &ok);
  if (ok)
  {
    auto positions = std::vector<vm::vec3d>{};
    vm::parse_all<double, 3>(str.toStdString(), std::back_inserter(positions));

    createBrush(m_document->map(), positions);
  }
}

void MapWindow::debugCreateCube()
{
  auto ok = false;
  const auto str = QInputDialog::getText(
    this, "Create Cube", "Enter bounding box size", QLineEdit::Normal, "", &ok);
  if (ok)
  {
    const auto size = str.toDouble();
    const auto bounds = vm::bbox3d{size / 2.0};
    const auto positions = bounds.vertices() | kdl::ranges::to<std::vector>();

    createBrush(m_document->map(), positions);
  }
}

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wold-style-cast"
#pragma clang diagnostic ignored "-Wcast-qual"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#endif
static void debugSegfault()
{
  volatile void* test = nullptr;
  printf("%p\n", *((void**)test));
}
#ifdef __clang__
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

[[noreturn]] static void debugException()
{
  const auto e = std::runtime_error{"Let's crash!"};
  throw e;
}

void MapWindow::debugCrash()
{
  auto items = QStringList{};
  items << "Null pointer dereference"
        << "Unhandled exception"
        << "Contract failed";

  bool ok;
  const auto item =
    QInputDialog::getItem(this, "Crash", "Choose a crash type", items, 0, false, &ok);
  if (ok)
  {
    const auto idx = items.indexOf(item);
    if (idx == 0)
    {
      debugSegfault();
    }
    else if (idx == 1)
    {
      debugException();
    }
    else if (idx == 2)
    {
      contract_assert(false);
    }
  }
}

void MapWindow::debugThrowExceptionDuringCommand()
{
  auto& map = m_document->map();
  map.throwExceptionDuringCommand();
}

void MapWindow::debugSetWindowSize()
{
  auto ok = false;
  const auto str = QInputDialog::getText(
    this, "Window Size", "Enter Size (W H)", QLineEdit::Normal, "1920 1080", &ok);
  if (ok)
  {
    if (const auto size = parse<int, 2>(str))
    {
      resize(size->x(), size->y());
    }
  }
}

void MapWindow::debugShowPalette()
{
  auto* window = new DebugPaletteWindow{this};
  showModelessDialog(window);
}

} // namespace tb::ui

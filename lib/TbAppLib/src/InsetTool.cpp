/*
 Copyright (C) 2026 Kristian Duske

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

#include "ui/InsetTool.h"

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/NodeContents.h"
#include "mdl/NodeTree.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/BrushRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "render/SelectionBoundsRenderer.h"
#include "ui/MapDocument.h"

#include "kd/flat_map.h"
#include "kd/ranges/to.h"
#include "kd/result.h"

#include "vm/distance.h"
#include "vm/mat_ext.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <limits>
#include <ranges>
#include <unordered_set>

namespace tb::ui
{

const mdl::HitType::Type InsetTool::VolumeVertexHitType = mdl::HitType::freeType();
const mdl::HitType::Type InsetTool::VolumeEdgeHitType = mdl::HitType::freeType();
const mdl::HitType::Type InsetTool::VolumeFaceHitType = mdl::HitType::freeType();

InsetTool::InsetTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
  , m_polyhedron{std::make_unique<mdl::Polyhedron3>()}
  , m_brushRenderer{std::make_unique<render::BrushRenderer>()}
{
}

InsetTool::~InsetTool()
{
  clearVolume();
}

bool InsetTool::doActivate()
{
  connectObservers();
  m_dragging = false;
  clearVolume();
  refreshViews();
  return true;
}

bool InsetTool::doDeactivate()
{
  m_notifierConnection.disconnect();
  m_dragging = false;
  clearVolume();
  refreshViews();
  return true;
}

const mdl::Grid& InsetTool::grid() const
{
  return m_document.map().grid();
}

double InsetTool::gridStep() const
{
  return mdl::Grid::actualSize(m_document.map().grid().size());
}

const vm::bbox3d& InsetTool::worldBounds() const
{
  return m_document.map().worldBounds();
}

bool InsetTool::snapToGrid() const
{
  return m_snapToGrid;
}

void InsetTool::setSnapToGrid(const bool snapToGrid)
{
  if (m_snapToGrid != snapToGrid)
  {
    m_snapToGrid = snapToGrid;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool InsetTool::dragging() const
{
  return m_dragging;
}

void InsetTool::setDragging(const bool dragging)
{
  m_dragging = dragging;
}

const mdl::Polyhedron3& InsetTool::polyhedron() const
{
  return *m_polyhedron;
}

bool InsetTool::hasDrawingShape() const
{
  return !m_polyhedron->empty();
}

std::optional<mdl::Brush> InsetTool::buildBrushFromPolyhedron(
  const mdl::Polyhedron3& polyhedron) const
{
  if (!polyhedron.closed())
  {
    return std::nullopt;
  }

  const auto& map = m_document.map();
  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

  auto res = builder.createBrush(polyhedron, map.currentMaterialName());
  if (!res.is_success())
  {
    return std::nullopt;
  }
  return std::move(res.value());
}

void InsetTool::updatePolyhedron(const mdl::Polyhedron3& polyhedron)
{
  *m_polyhedron = polyhedron;
  if (!m_volumeBrush)
  {
    if (m_polyhedron->closed())
    {
      if (auto brush = buildBrushFromPolyhedron(*m_polyhedron))
      {
        m_brushRenderer->clear();
        m_volumePreviewNode = std::make_unique<mdl::BrushNode>(std::move(*brush));
        m_brushRenderer->addBrush(*m_volumePreviewNode);
      }
      else
      {
        rebuildPreviewNode();
      }
    }
    else
    {
      rebuildPreviewNode();
    }
  }
  refreshViews();
}

void InsetTool::commitPolyhedronChange(
  const mdl::Polyhedron3& previousPolyhedron,
  const mdl::Polyhedron3& newPolyhedron,
  std::string actionName)
{
  if (previousPolyhedron == newPolyhedron)
  {
    updatePolyhedron(newPolyhedron);
    return;
  }

  m_undoStack.push_back(
    HistoryEntry{std::move(actionName), StateSnapshot{previousPolyhedron, std::nullopt}});
  m_redoStack.clear();

  if (newPolyhedron.closed())
  {
    if (auto brush = buildBrushFromPolyhedron(newPolyhedron))
    {
      *m_polyhedron = mdl::Polyhedron3{};
      m_volumeBrush = std::move(*brush);
      rebuildPreviewNode();
      volumeDidChangeNotifier();
      undoStateDidChangeNotifier();
      refreshViews();
      return;
    }
  }

  updatePolyhedron(newPolyhedron);
  volumeDidChangeNotifier();
  undoStateDidChangeNotifier();
  refreshViews();
}

bool InsetTool::promotePolyhedronToVolume(
  const mdl::Polyhedron3& previousPolyhedron, std::string actionName)
{
  if (!m_polyhedron->closed())
  {
    updatePolyhedron(previousPolyhedron);
    volumeDidChangeNotifier();
    return false;
  }

  auto brush = buildBrushFromPolyhedron(*m_polyhedron);
  if (!brush)
  {
    updatePolyhedron(previousPolyhedron);
    volumeDidChangeNotifier();
    return false;
  }

  m_undoStack.push_back(
    HistoryEntry{std::move(actionName), StateSnapshot{previousPolyhedron, std::nullopt}});
  m_redoStack.clear();

  *m_polyhedron = mdl::Polyhedron3{};
  m_volumeBrush = std::move(*brush);
  rebuildPreviewNode();
  volumeDidChangeNotifier();
  undoStateDidChangeNotifier();
  refreshViews();
  return true;
}

void InsetTool::recordVolumeEdit(const mdl::Brush& previousBrush, std::string actionName)
{
  if (!m_volumeBrush || *m_volumeBrush == previousBrush)
  {
    return;
  }

  m_undoStack.push_back(
    HistoryEntry{std::move(actionName), StateSnapshot{mdl::Polyhedron3{}, previousBrush}});
  m_redoStack.clear();
  undoStateDidChangeNotifier();
}

bool InsetTool::canUndo() const
{
  return !m_undoStack.empty();
}

bool InsetTool::canRedo() const
{
  return !m_redoStack.empty();
}

const std::string* InsetTool::undoName() const
{
  return m_undoStack.empty() ? nullptr : &m_undoStack.back().name;
}

const std::string* InsetTool::redoName() const
{
  return m_redoStack.empty() ? nullptr : &m_redoStack.back().name;
}

bool InsetTool::undo()
{
  if (m_undoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_undoStack.back());
  m_undoStack.pop_back();
  m_redoStack.push_back(
    HistoryEntry{entry.name, StateSnapshot{*m_polyhedron, m_volumeBrush}});

  *m_polyhedron = std::move(entry.state.polyhedron);
  m_volumeBrush = std::move(entry.state.volumeBrush);
  if (m_volumeBrush)
  {
    rebuildPreviewNode();
  }
  else
  {
    updatePolyhedron(*m_polyhedron);
  }
  volumeDidChangeNotifier();
  undoStateDidChangeNotifier();
  refreshViews();
  return true;
}

bool InsetTool::redo()
{
  if (m_redoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_redoStack.back());
  m_redoStack.pop_back();
  m_undoStack.push_back(
    HistoryEntry{entry.name, StateSnapshot{*m_polyhedron, m_volumeBrush}});

  *m_polyhedron = std::move(entry.state.polyhedron);
  m_volumeBrush = std::move(entry.state.volumeBrush);
  if (m_volumeBrush)
  {
    rebuildPreviewNode();
  }
  else
  {
    updatePolyhedron(*m_polyhedron);
  }
  volumeDidChangeNotifier();
  undoStateDidChangeNotifier();
  refreshViews();
  return true;
}

void InsetTool::clearHistory()
{
  const bool hadHistory = !m_undoStack.empty() || !m_redoStack.empty();
  m_undoStack.clear();
  m_redoStack.clear();
  if (hadHistory)
  {
    undoStateDidChangeNotifier();
  }
}

void InsetTool::clearRedoHistory()
{
  if (!m_redoStack.empty())
  {
    m_redoStack.clear();
    undoStateDidChangeNotifier();
  }
}

bool InsetTool::hasVolume() const
{
  return m_volumeBrush.has_value();
}

const std::optional<mdl::Brush>& InsetTool::volumeBrush() const
{
  return m_volumeBrush;
}

void InsetTool::setVolumeBrush(mdl::Brush brush)
{
  *m_polyhedron = mdl::Polyhedron3{};
  m_volumeBrush = std::move(brush);
  rebuildPreviewNode();
  volumeDidChangeNotifier();
  refreshViews();
}

bool InsetTool::setVolumeFromBounds(const vm::bbox3d& bounds)
{
  if (bounds.is_empty())
  {
    return false;
  }

  const auto& map = m_document.map();
  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

  auto res = builder.createCuboid(bounds, map.currentMaterialName());
  if (!res.is_success())
  {
    return false;
  }

  setVolumeBrush(std::move(res.value()));
  return true;
}

void InsetTool::clearVolume()
{
  if (
    !m_volumeBrush && !m_volumePreviewNode && m_polyhedron->empty()
    && m_undoStack.empty() && m_redoStack.empty())
  {
    return;
  }
  m_brushRenderer->clear();
  m_volumeBrush = std::nullopt;
  m_volumePreviewNode.reset();
  *m_polyhedron = mdl::Polyhedron3{};
  clearHistory();
  volumeDidChangeNotifier();
  refreshViews();
}

bool InsetTool::moveVolumeVertex(
  const vm::vec3d& oldPos, const vm::vec3d& delta, mdl::Brush& base)
{
  mdl::Brush candidate = base;
  const auto res = candidate.transformVertices(
    worldBounds(), {oldPos}, vm::translation_matrix(delta), false);
  if (!res.is_success())
  {
    return false;
  }
  setVolumeBrush(std::move(candidate));
  return true;
}

bool InsetTool::moveVolumeEdge(
  const vm::segment3d& oldSeg, const vm::vec3d& delta, mdl::Brush& base)
{
  mdl::Brush candidate = base;
  const auto res = candidate.transformEdges(
    worldBounds(), {oldSeg}, vm::translation_matrix(delta), false);
  if (!res.is_success())
  {
    return false;
  }
  setVolumeBrush(std::move(candidate));
  return true;
}

bool InsetTool::extrudeVolumeFace(
  const size_t faceIndex, const vm::vec3d& normalDelta, mdl::Brush& base)
{
  if (faceIndex >= base.faceCount())
  {
    return false;
  }
  mdl::Brush candidate = base;
  const auto res = candidate.moveBoundary(worldBounds(), faceIndex, normalDelta, false);
  if (!res.is_success())
  {
    return false;
  }
  setVolumeBrush(std::move(candidate));
  return true;
}

bool InsetTool::moveVolume(const vm::vec3d& delta)
{
  if (!m_volumeBrush)
  {
    return false;
  }
  mdl::Brush candidate = *m_volumeBrush;
  const auto res =
    candidate.transform(worldBounds(), vm::translation_matrix(delta), false);
  if (!res.is_success())
  {
    return false;
  }
  setVolumeBrush(std::move(candidate));
  return true;
}

std::optional<mdl::Hit> InsetTool::pickVolume(
  const vm::ray3d& pickRay, const gl::Camera& camera, const double handleRadius) const
{
  if (!m_volumeBrush)
  {
    return std::nullopt;
  }

  // 1. Vertex handles (highest priority)
  std::optional<mdl::Hit> bestVertexHit;
  double bestVertexDist = std::numeric_limits<double>::max();
  for (const auto* v : m_volumeBrush->vertices())
  {
    const vm::vec3d pos = v->position();
    if (const auto rayDist = camera.pickPointHandle(pickRay, pos, handleRadius * 1.4))
    {
      if (*rayDist < bestVertexDist)
      {
        bestVertexDist = *rayDist;
        bestVertexHit = mdl::Hit{
          VolumeVertexHitType, *rayDist, vm::point_at_distance(pickRay, *rayDist), pos};
      }
    }
  }
  if (bestVertexHit)
  {
    return bestVertexHit;
  }

  // 2. Edge handles
  std::optional<mdl::Hit> bestEdgeHit;
  double bestEdgeDist = std::numeric_limits<double>::max();
  for (const auto* edge : m_volumeBrush->edges())
  {
    const vm::segment3d seg = edge->segment();
    if (const auto rayDist = camera.pickLineSegmentHandle(pickRay, seg, handleRadius))
    {
      if (*rayDist < bestEdgeDist)
      {
        bestEdgeDist = *rayDist;
        bestEdgeHit = mdl::Hit{
          VolumeEdgeHitType, *rayDist, vm::point_at_distance(pickRay, *rayDist), seg};
      }
    }
  }
  if (bestEdgeHit)
  {
    return bestEdgeHit;
  }

  // 3. Volume faces
  std::optional<mdl::Hit> bestFaceHit;
  double bestFaceDist = std::numeric_limits<double>::max();
  for (size_t i = 0u; i < m_volumeBrush->faceCount(); ++i)
  {
    const auto& face = m_volumeBrush->face(i);
    if (const auto rayDist = face.intersectWithRay(pickRay))
    {
      if (*rayDist < bestFaceDist)
      {
        bestFaceDist = *rayDist;
        bestFaceHit = mdl::Hit{
          VolumeFaceHitType,
          *rayDist,
          vm::point_at_distance(pickRay, *rayDist),
          InsetVolumeFaceHit{
            i, vm::normalize(face.boundary().normal), face.boundsCenter()}};
      }
    }
  }
  return bestFaceHit;
}

bool InsetTool::canPerformInset() const
{
  return hasVolume() && !m_dragging;
}

bool InsetTool::performInset()
{
  if (!m_volumeBrush)
  {
    return false;
  }

  auto& map = m_document.map();
  const auto& selection = map.selection();
  const auto& editorContext = map.editorContext();
  const auto volBounds = m_volumeBrush->bounds();
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& worldBounds = map.worldBounds();
  const auto defaultMaterial = map.currentMaterialName();
  const double step = gridStep();

  std::vector<mdl::BrushNode*> targetBrushes;
  std::vector<mdl::PatchNode*> targetPatches;

  if (selection.hasBrushes() || selection.hasPatches())
  {
    for (auto* b : selection.brushes)
    {
      if (b && !b->locked() && editorContext.visible(*b)
          && b->logicalBounds().intersects(volBounds))
      {
        targetBrushes.push_back(b);
      }
    }
    for (auto* p : selection.patches)
    {
      if (p && !p->locked() && editorContext.visible(*p)
          && p->logicalBounds().intersects(volBounds))
      {
        targetPatches.push_back(p);
      }
    }
  }
  else
  {
    for (auto* node : map.worldNode().nodeTree().find_intersectors(volBounds))
    {
      if (
        !node || node->locked() || !editorContext.visible(*node)
        || mdl::findOutermostClosedGroup(node) != nullptr)
      {
        continue;
      }
      if (auto* b = dynamic_cast<mdl::BrushNode*>(node))
      {
        targetBrushes.push_back(b);
      }
      else if (auto* p = dynamic_cast<mdl::PatchNode*>(node))
      {
        targetPatches.push_back(p);
      }
    }
  }

  if (targetBrushes.empty() && targetPatches.empty())
  {
    return false;
  }

  std::vector<std::pair<mdl::Node*, std::vector<std::unique_ptr<mdl::BrushNode>>>>
    pendingFragmentsByParent;
  std::vector<mdl::Node*> nodesToRemove;
  std::vector<std::pair<mdl::Node*, mdl::NodeContents>> patchUpdates;
  std::vector<mdl::Node*> nodesToSelect;

  const bool hadSelection = selection.hasBrushes() || selection.hasPatches();

  for (auto* origBrush : targetBrushes)
  {
    if (!origBrush->brush().intersects(*m_volumeBrush))
    {
      continue;
    }

    auto results =
      origBrush->brush().subtract(mapFormat, worldBounds, defaultMaterial, *m_volumeBrush);

    std::vector<std::unique_ptr<mdl::BrushNode>> fragments;
    bool partialFailure = false;
    for (auto& res : results)
    {
      if (res.is_success())
      {
        fragments.push_back(std::make_unique<mdl::BrushNode>(std::move(res.value())));
      }
      else
      {
        partialFailure = true;
        break;
      }
    }

    if (partialFailure)
    {
      map.logger().warn()
        << "Inset: skipped brush whose CSG subtraction produced invalid geometry.";
      continue;
    }

    auto* parent = origBrush->parent() ? origBrush->parent() : &mdl::parentForNodes(map);
    pendingFragmentsByParent.emplace_back(parent, std::move(fragments));
    nodesToRemove.push_back(origBrush);
  }

  for (auto* origPatch : targetPatches)
  {
    auto res = mdl::insetPatchWithVolume(
      origPatch->patch(), *m_volumeBrush, m_snapToGrid, step, worldBounds);
    if (res.is_success())
    {
      patchUpdates.emplace_back(origPatch, mdl::NodeContents{std::move(res.value())});
      nodesToSelect.push_back(origPatch);
    }
  }

  if (nodesToRemove.empty() && patchUpdates.empty())
  {
    return false;
  }

  auto transaction = mdl::Transaction{map, "Inset Subtract"};
  bool ok = true;
  if (!patchUpdates.empty())
  {
    ok = mdl::updateNodeContents(map, "Inset Subtract", std::move(patchUpdates)) && ok;
  }
  if (ok && !nodesToRemove.empty())
  {
    kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>> nodesToAdd;
    for (auto& [parent, fragVec] : pendingFragmentsByParent)
    {
      auto& dest = nodesToAdd[parent];
      for (auto& fragPtr : fragVec)
      {
        dest.push_back(fragPtr.release());
      }
    }
    if (hadSelection)
    {
      mdl::deselectNodes(map, nodesToRemove);
    }
    const auto added = mdl::addNodes(map, nodesToAdd);
    mdl::removeNodes(map, nodesToRemove);
    if (hadSelection)
    {
      for (auto* n : added)
      {
        nodesToSelect.push_back(n);
      }
    }
  }
  if (ok && hadSelection && !nodesToSelect.empty())
  {
    mdl::selectNodes(map, nodesToSelect);
  }

  if (ok)
  {
    transaction.commit();
    clearVolume();
  }
  else
  {
    transaction.cancel();
  }

  refreshViews();
  return ok;
}

bool InsetTool::cancel()
{
  if (hasVolume() || hasDrawingShape())
  {
    clearVolume();
    return true;
  }
  return false;
}

void InsetTool::render(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult,
  const std::optional<vm::ray3d>& pickRay,
  const bool shiftDown) const
{
  if (m_volumePreviewNode && m_volumeBrush)
  {
    m_brushRenderer->setFaceColor(pref(Preferences::ClipFaceColor));
    m_brushRenderer->setEdgeColor(pref(Preferences::ClipHandleColor));
    m_brushRenderer->setShowEdges(true);
    m_brushRenderer->setShowOccludedEdges(true);
    m_brushRenderer->setOccludedEdgeColor(RgbaF{
      pref(Preferences::ClipHandleColor).to<RgbF>(),
      pref(Preferences::OccludedSelectedEdgeAlpha)});
    m_brushRenderer->setTint(true);
    m_brushRenderer->setTintColor(RgbaF{0.95f, 0.35f, 0.15f, 0.38f});
    m_brushRenderer->setForceTransparent(true);
    m_brushRenderer->setTransparencyAlpha(0.38f);
    m_brushRenderer->render(renderContext, renderBatch);

    auto boundsRenderer = render::SelectionBoundsRenderer{m_volumeBrush->bounds()};
    boundsRenderer.render(renderContext, renderBatch);

    auto renderService = render::RenderService{renderContext, renderBatch};
    renderService.setShowOccludedObjectsTransparent();

    std::vector<vm::vec3f> vertexHandles;
    vertexHandles.reserve(m_volumeBrush->vertexCount());
    for (const auto* v : m_volumeBrush->vertices())
    {
      vertexHandles.emplace_back(v->position());
    }
    renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
    renderService.renderHandles(vertexHandles);

    // Highlight active hover target (vertex, edge, or face)
    using namespace mdl::HitFilters;
    if (const auto& hit = pickResult.first(
          type(VolumeVertexHitType | VolumeEdgeHitType | VolumeFaceHitType));
        hit.isMatch())
    {
      renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
      if (hit.hasType(VolumeVertexHitType))
      {
        renderService.renderHandleHighlight(vm::vec3f{hit.target<vm::vec3d>()});
      }
      else if (hit.hasType(VolumeEdgeHitType))
      {
        const auto& seg = hit.target<vm::segment3d>();
        renderService.setLineWidth(3.0f);
        renderService.renderLine(vm::vec3f{seg.start()}, vm::vec3f{seg.end()});
      }
      else if (hit.hasType(VolumeFaceHitType))
      {
        const auto& faceHit = hit.target<InsetVolumeFaceHit>();
        if (faceHit.faceIndex < m_volumeBrush->faceCount())
        {
          const auto poly = m_volumeBrush->face(faceHit.faceIndex).polygon();
          std::vector<vm::vec3f> verts;
          verts.reserve(poly.vertices().size());
          for (const auto& v : poly.vertices())
          {
            verts.emplace_back(v);
          }
          renderService.setLineWidth(2.5f);
          renderService.renderPolygonOutline(verts);
          renderService.renderHandleHighlight(vm::vec3f{faceHit.center});
        }
      }
    }

    const auto size = m_volumeBrush->bounds().size();
    renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    renderService.renderHeadsUp(fmt::format(
      "Inset Volume: {:.0f} x {:.0f} x {:.0f}{} | Drag faces/edges/verts (Alt = Move), "
      "Enter = Subtract, Esc = Clear",
      size.x(),
      size.y(),
      size.z(),
      m_snapToGrid ? " [Grid]" : ""));
    return;
  }

  if (m_polyhedron->empty())
  {
    return;
  }

  if (m_volumePreviewNode)
  {
    m_brushRenderer->setFaceColor(pref(Preferences::ClipFaceColor));
    m_brushRenderer->setEdgeColor(pref(Preferences::ClipHandleColor));
    m_brushRenderer->setShowEdges(true);
    m_brushRenderer->setShowOccludedEdges(true);
    m_brushRenderer->setOccludedEdgeColor(RgbaF{
      pref(Preferences::ClipHandleColor).to<RgbF>(),
      pref(Preferences::OccludedSelectedEdgeAlpha)});
    m_brushRenderer->setTint(true);
    m_brushRenderer->setTintColor(RgbaF{0.95f, 0.35f, 0.15f, 0.38f});
    m_brushRenderer->setForceTransparent(true);
    m_brushRenderer->setTransparencyAlpha(0.38f);
    m_brushRenderer->render(renderContext, renderBatch);

    auto boundsRenderer =
      render::SelectionBoundsRenderer{m_volumePreviewNode->logicalBounds()};
    boundsRenderer.render(renderContext, renderBatch);
  }

  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
  renderService.setLineWidth(2.0f);

  for (const auto* edge : m_polyhedron->edges())
  {
    renderService.renderLine(
      vm::vec3f{edge->firstVertex()->position()},
      vm::vec3f{edge->secondVertex()->position()});
  }

  for (const auto* vertex : m_polyhedron->vertices())
  {
    renderService.renderHandle(vm::vec3f{vertex->position()});
  }

  if (m_polyhedron->polygon() && shiftDown && pickRay)
  {
    if (m_polyhedron->pickFace(*pickRay))
    {
      const auto* face = m_polyhedron->faces().front();
      const auto pos3 = face->vertexPositions();
      auto pos3f = pos3 | std::views::transform([](const auto& pos) {
                     return vm::vec3f{pos};
                   })
                   | kdl::ranges::to<std::vector>();

      renderService.setForegroundColor(
        RgbaF{pref(Preferences::ClipHandleColor).to<RgbF>(), 0.45f});
      renderService.renderFilledPolygon(pos3f);

      std::ranges::reverse(pos3f);
      renderService.renderFilledPolygon(pos3f);
    }
  }

  renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
  renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
  if (m_polyhedron->polygon())
  {
    renderService.renderHeadsUp(fmt::format(
      "Inset Shape: {} vertices{} | Shift+Drag face to extrude volume, Esc = Clear",
      m_polyhedron->vertexCount(),
      m_snapToGrid ? " [Grid]" : ""));
  }
  else
  {
    renderService.renderHeadsUp(fmt::format(
      "Inset Shape: {} vertices{} | Click to add vertices (3+ for polygon), Esc = Clear",
      m_polyhedron->vertexCount(),
      m_snapToGrid ? " [Grid]" : ""));
  }
}

void InsetTool::rebuildPreviewNode()
{
  m_brushRenderer->clear();
  if (!m_volumeBrush)
  {
    m_volumePreviewNode.reset();
    return;
  }

  m_volumePreviewNode = std::make_unique<mdl::BrushNode>(*m_volumeBrush);
  m_brushRenderer->addBrush(*m_volumePreviewNode);
}

void InsetTool::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect(
    this, &InsetTool::documentWasLoaded);
}

void InsetTool::documentWasLoaded()
{
  clearVolume();
}

} // namespace tb::ui

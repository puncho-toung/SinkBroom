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

#include "ui/BevelTool.h"

#include "base/Color.h"
#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "gl/MaterialManager.h"
#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GeometryDeformOps.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Node.h"
#include "mdl/NodeContents.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/BrushRenderer.h"
#include "render/PatchRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "ui/MapDocument.h"

#include "kd/overload.h"
#include "kd/result.h"
#include "kd/task_manager.h"

#include "vm/bbox.h"
#include "vm/distance.h"
#include "vm/intersection.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tb::ui
{
namespace
{

vm::segment3d canonicalizeSegment(const vm::segment3d& seg)
{
  const vm::vec3d a = seg.start();
  const vm::vec3d b = seg.end();
  if (a < b)
  {
    return vm::segment3d{a, b};
  }
  return vm::segment3d{b, a};
}

bool segmentsMatch(const vm::segment3d& lhs, const vm::segment3d& rhs)
{
  constexpr double Eps = 0.05;
  return (vm::is_equal(lhs.start(), rhs.start(), Eps)
          && vm::is_equal(lhs.end(), rhs.end(), Eps))
         || (vm::is_equal(lhs.start(), rhs.end(), Eps)
             && vm::is_equal(lhs.end(), rhs.start(), Eps));
}

std::optional<double> rayCouldHitBoundsDist(
  const vm::ray3d& pickRay,
  const gl::Camera& camera,
  const vm::bbox3d& bounds,
  const double handleRadius)
{
  const auto& camDir = camera.direction();
  const auto farCorner = vm::vec3f{
    static_cast<float>(camDir.x() >= 0.0f ? bounds.max.x() : bounds.min.x()),
    static_cast<float>(camDir.y() >= 0.0f ? bounds.max.y() : bounds.min.y()),
    static_cast<float>(camDir.z() >= 0.0f ? bounds.max.z() : bounds.min.z())};
  const auto maxScale = static_cast<double>(camera.perspectiveScalingFactor(farCorner));
  const auto pad = std::max(4.0, 2.5 * handleRadius * std::max(0.0, maxScale));
  const auto expanded = bounds.expand(pad);
  if (expanded.contains(pickRay.origin))
  {
    return 0.0;
  }
  return vm::intersect_ray_bbox(pickRay, expanded);
}

std::optional<double> pickSegmentWith2DFallback(
  const vm::ray3d& pickRay,
  const gl::Camera& camera,
  const vm::segment3d& seg,
  const double handleRadius)
{
  if (const auto rayDist = camera.pickLineSegmentHandle(pickRay, seg, handleRadius))
  {
    return rayDist;
  }
  if (camera.orthographicProjection())
  {
    const auto edgeVec = seg.end() - seg.start();
    if (!vm::is_zero(edgeVec, 1e-6))
    {
      const auto edgeDir = vm::normalize(edgeVec);
      if (std::abs(vm::dot(edgeDir, pickRay.direction)) > 0.99)
      {
        const double dStart = vm::dot(seg.start() - pickRay.origin, pickRay.direction);
        const double dEnd = vm::dot(seg.end() - pickRay.origin, pickRay.direction);
        const vm::vec3d closerEnd = dStart <= dEnd ? seg.start() : seg.end();
        if (const auto ptDist = camera.pickPointHandle(pickRay, closerEnd, handleRadius))
        {
          // Slight tie-breaker so clicking a 2D corner picks the end-on edge over
          // co-terminal horizontal edges meeting at the same screen point.
          return std::max(0.0, *ptDist - 1e-2);
        }
      }
    }
  }
  return std::nullopt;
}

bool isEndOnIn2D(const render::RenderContext& renderContext, const vm::segment3d& seg)
{
  if (!renderContext.render2D())
  {
    return false;
  }
  const auto edgeVec = seg.end() - seg.start();
  if (vm::is_zero(edgeVec, 1e-6))
  {
    return true;
  }
  const auto edgeDir = vm::normalize(edgeVec);
  const auto camDir = vm::vec3d{renderContext.camera().direction()};
  return std::abs(vm::dot(edgeDir, camDir)) > 0.99;
}

double effectiveBevelRadius(
  const double radius, const bool snapToGrid, const double gridStep)
{
  if (!std::isfinite(radius) || radius <= 1e-4)
  {
    return 0.0;
  }
  const double step = std::max(1e-3, gridStep);
  return snapToGrid ? std::max(step, std::round(radius / step) * step)
                    : std::max(0.5, radius);
}

} // namespace

const mdl::HitType::Type BevelTool::BrushEdgeHitType = mdl::HitType::freeType();
const mdl::HitType::Type BevelTool::PatchEdgeHitType = mdl::HitType::freeType();

BevelTool::BevelTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
  , m_brushRenderer{std::make_unique<render::BrushRenderer>()}
  , m_patchRenderer{std::make_unique<render::PatchRenderer>(document.map().editorContext())}
  , m_peerBrushRenderer{std::make_unique<render::BrushRenderer>()}
  , m_peerPatchRenderer{
      std::make_unique<render::PatchRenderer>(document.map().editorContext())}
{
}

BevelTool::~BevelTool()
{
  clearPreview();
}

bool BevelTool::doActivate()
{
  connectObservers();
  m_dragging = false;
  m_dragSegments = MinSegments;
  m_dragRadius = 0.0;
  m_lastBevelAllSummary = {};
  m_restorePreviewAfterMaterialChange = false;
  m_patchOuterEdgeCache.clear();
  m_selectedPatchTree.reset();
  clearPreview();
  pruneInvalidSelections();
  refreshViews();
  return true;
}

bool BevelTool::doDeactivate()
{
  m_notifierConnection.disconnect();
  m_dragging = false;
  m_dragSegments = MinSegments;
  m_dragRadius = 0.0;
  m_lastBevelAllSummary = {};
  m_restorePreviewAfterMaterialChange = false;
  m_patchOuterEdgeCache.clear();
  m_selectedPatchTree.reset();
  clearPreview();
  m_selectedBrushEdges.clear();
  m_selectedPatchEdges.clear();
  refreshViews();
  return true;
}

const mdl::Grid& BevelTool::grid() const
{
  return m_document.map().grid();
}

double BevelTool::gridStep() const
{
  return mdl::Grid::actualSize(m_document.map().grid().size());
}

bool BevelTool::applies() const
{
  return m_document.map().selection().hasOnlyGeometryNodes();
}

int BevelTool::segments() const
{
  return m_segments;
}

void BevelTool::setSegments(const int segments)
{
  const int clamped = std::clamp(segments, MinSegments, MaxSegments);
  if (m_segments != clamped)
  {
    m_segments = clamped;
    if (!m_dragging && (hasPreview() || m_previewFailed))
    {
      updatePreview();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

double BevelTool::radius() const
{
  return m_radius;
}

void BevelTool::setRadius(const double radius)
{
  const double clamped = std::clamp(radius, 0.0, 4096.0);
  if (std::abs(m_radius - clamped) > 1e-6)
  {
    m_radius = clamped;
    if (!m_dragging && (hasPreview() || m_previewFailed))
    {
      updatePreview();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool BevelTool::snapToGrid() const
{
  return m_snapToGrid;
}

void BevelTool::setSnapToGrid(const bool snapToGrid)
{
  if (m_snapToGrid != snapToGrid)
  {
    m_snapToGrid = snapToGrid;
    if (m_dragging || hasPreview() || m_previewFailed)
    {
      updatePreview();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool BevelTool::dragging() const
{
  return m_dragging;
}

int BevelTool::dragSegments() const
{
  return m_dragSegments;
}

double BevelTool::dragRadius() const
{
  return m_dragRadius;
}

int BevelTool::activeSegments() const
{
  return m_dragging ? m_dragSegments : m_segments;
}

double BevelTool::activeRadius() const
{
  return m_dragging ? m_dragRadius : m_radius;
}

int BevelTool::previewSegments() const
{
  return hasPreview() ? m_previewSegments : activeSegments();
}

double BevelTool::previewRadius() const
{
  return hasPreview() ? m_previewRadius : activeRadius();
}

bool BevelTool::previewFailed() const
{
  return m_previewFailed;
}

size_t BevelTool::previewRevision() const
{
  return m_previewRevision;
}

bool BevelTool::hasUnlockedSelectedBrushes() const
{
  return std::ranges::any_of(
    m_document.map().selection().brushes,
    [](const auto* brushNode) { return brushNode && !brushNode->locked(); });
}

const BevelAllSummary& BevelTool::lastBevelAllSummary() const
{
  return m_lastBevelAllSummary;
}

bool BevelTool::hasSelectedEdges() const
{
  return !m_selectedBrushEdges.empty() || !m_selectedPatchEdges.empty();
}

size_t BevelTool::selectedEdgeCount() const
{
  return m_selectedBrushEdges.size() + m_selectedPatchEdges.size();
}

const std::vector<BevelBrushEdge>& BevelTool::selectedBrushEdges() const
{
  return m_selectedBrushEdges;
}

const std::vector<BevelPatchEdge>& BevelTool::selectedPatchEdges() const
{
  return m_selectedPatchEdges;
}

bool BevelTool::isEdgeSelected(
  mdl::BrushNode* brushNode, const vm::segment3d& segment) const
{
  return std::ranges::any_of(m_selectedBrushEdges, [&](const auto& entry) {
    return entry.brushNode == brushNode && segmentsMatch(entry.segment, segment);
  });
}

bool BevelTool::isPatchEdgeSelected(
  mdl::PatchNode* patchNode, const mdl::PatchEdgeSide side) const
{
  return std::ranges::any_of(m_selectedPatchEdges, [&](const auto& entry) {
    return entry.patchNode == patchNode && entry.side == side;
  });
}

void BevelTool::selectEdge(
  mdl::BrushNode* brushNode, const vm::segment3d& segment, const bool toggle)
{
  if (!brushNode)
  {
    return;
  }

  const vm::segment3d canon = canonicalizeSegment(segment);
  if (!toggle)
  {
    m_selectedBrushEdges.clear();
    m_selectedPatchEdges.clear();
    m_selectedBrushEdges.push_back(BevelBrushEdge{brushNode, canon});
  }
  else
  {
    const auto it = std::ranges::find_if(m_selectedBrushEdges, [&](const auto& entry) {
      return entry.brushNode == brushNode && segmentsMatch(entry.segment, canon);
    });
    if (it != m_selectedBrushEdges.end())
    {
      m_selectedBrushEdges.erase(it);
    }
    else
    {
      m_selectedBrushEdges.push_back(BevelBrushEdge{brushNode, canon});
    }
  }

  m_hasPreviewCacheKey = false;
  selectionDidChangeNotifier();
  refreshViews();
}

void BevelTool::selectPatchEdge(
  mdl::PatchNode* patchNode, const mdl::PatchEdgeSide side, const bool toggle)
{
  if (!patchNode)
  {
    return;
  }

  if (!toggle)
  {
    m_selectedBrushEdges.clear();
    m_selectedPatchEdges.clear();
    m_selectedPatchEdges.push_back(BevelPatchEdge{patchNode, side});
  }
  else
  {
    const auto it = std::ranges::find_if(m_selectedPatchEdges, [&](const auto& entry) {
      return entry.patchNode == patchNode && entry.side == side;
    });
    if (it != m_selectedPatchEdges.end())
    {
      m_selectedPatchEdges.erase(it);
    }
    else
    {
      m_selectedPatchEdges.push_back(BevelPatchEdge{patchNode, side});
    }
  }

  m_hasPreviewCacheKey = false;
  selectionDidChangeNotifier();
  refreshViews();
}

void BevelTool::selectEdges(
  const std::vector<BevelBrushEdge>& brushEdges,
  const std::vector<BevelPatchEdge>& patchEdges,
  const bool add)
{
  if (!add)
  {
    m_selectedBrushEdges.clear();
    m_selectedPatchEdges.clear();
  }

  for (const auto& entry : brushEdges)
  {
    if (entry.brushNode && !isEdgeSelected(entry.brushNode, entry.segment))
    {
      m_selectedBrushEdges.push_back(
        BevelBrushEdge{entry.brushNode, canonicalizeSegment(entry.segment)});
    }
  }
  for (const auto& entry : patchEdges)
  {
    if (entry.patchNode && !isPatchEdgeSelected(entry.patchNode, entry.side))
    {
      m_selectedPatchEdges.push_back(entry);
    }
  }

  m_hasPreviewCacheKey = false;
  selectionDidChangeNotifier();
  refreshViews();
}

void BevelTool::clearSelection()
{
  m_restorePreviewAfterMaterialChange = false;
  if (!hasSelectedEdges() && !hasPreview() && !m_previewFailed)
  {
    return;
  }
  m_selectedBrushEdges.clear();
  m_selectedPatchEdges.clear();
  clearPreview();
  selectionDidChangeNotifier();
  refreshViews();
}

std::optional<mdl::Hit> BevelTool::pickEdge(
  const vm::ray3d& pickRay, const gl::Camera& camera, const double handleRadius) const
{
  constexpr size_t SpatialPickThreshold = 64u;

  const auto& map = m_document.map();
  const auto& selection = map.selection();

  std::optional<mdl::Hit> bestHit;
  double bestRayDist = std::numeric_limits<double>::max();

  const auto boundsPredicate = [&](const vm::bbox3d& bounds) {
    const auto hitDist = rayCouldHitBoundsDist(pickRay, camera, bounds, handleRadius);
    return hitDist.has_value()
           && (bestRayDist == std::numeric_limits<double>::max()
               || *hitDist <= bestRayDist + 1.0);
  };

  const auto testBrush = [&](mdl::BrushNode* brushNode) {
    if (!brushNode || brushNode->locked() || !map.editorContext().visible(*brushNode))
    {
      return;
    }
    if (!boundsPredicate(brushNode->logicalBounds()))
    {
      return;
    }

    for (const auto* edge : brushNode->brush().edges())
    {
      const vm::segment3d seg = edge->segment();
      if (const auto rayDist = pickSegmentWith2DFallback(pickRay, camera, seg, handleRadius))
      {
        if (*rayDist < bestRayDist)
        {
          bestRayDist = *rayDist;
          const vm::vec3d hitPt = vm::point_at_distance(pickRay, *rayDist);
          bestHit = mdl::Hit{
            BrushEdgeHitType,
            *rayDist,
            hitPt,
            BevelBrushEdge{brushNode, canonicalizeSegment(seg)}};
        }
      }
    }
  };

  const auto testPatch = [&](mdl::PatchNode* patchNode) {
    if (!patchNode || patchNode->locked() || !map.editorContext().visible(*patchNode))
    {
      return;
    }
    if (!boundsPredicate(patchNode->logicalBounds()))
    {
      return;
    }

    for (const auto& edgeInfo : cachedPatchOuterEdges(*patchNode))
    {
      for (size_t i = 0u; i + 1u < edgeInfo.polyline.size(); ++i)
      {
        const vm::segment3d seg{edgeInfo.polyline[i], edgeInfo.polyline[i + 1u]};
        if (
          const auto rayDist =
            pickSegmentWith2DFallback(pickRay, camera, seg, handleRadius))
        {
          if (*rayDist < bestRayDist)
          {
            bestRayDist = *rayDist;
            const vm::vec3d hitPt = vm::point_at_distance(pickRay, *rayDist);
            bestHit = mdl::Hit{
              PatchEdgeHitType,
              *rayDist,
              hitPt,
              BevelPatchEdge{patchNode, edgeInfo.side}};
          }
        }
      }
    }
  };

  if (selection.brushes.size() > SpatialPickThreshold && !map.worldNode().nodeTree().empty())
  {
    map.worldNode().nodeTree().visit_intersecting(
      boundsPredicate, [&](mdl::Node* node) {
        if (node && node->selected())
        {
          if (auto* brushNode = dynamic_cast<mdl::BrushNode*>(node))
          {
            testBrush(brushNode);
          }
        }
      });
  }
  else
  {
    for (auto* brushNode : selection.brushes)
    {
      testBrush(brushNode);
    }
  }

  if (selection.patches.size() > SpatialPickThreshold && active())
  {
    if (!m_selectedPatchTree)
    {
      auto items = std::vector<std::pair<vm::bbox3d, mdl::PatchNode*>>{};
      items.reserve(selection.patches.size());
      for (auto* patchNode : selection.patches)
      {
        if (patchNode)
        {
          items.emplace_back(patchNode->logicalBounds(), patchNode);
        }
      }
      m_selectedPatchTree.emplace();
      m_selectedPatchTree->build(std::move(items));
    }
    m_selectedPatchTree->visit_intersecting(
      boundsPredicate, [&](mdl::PatchNode* patchNode) { testPatch(patchNode); });
  }
  else
  {
    for (auto* patchNode : selection.patches)
    {
      testPatch(patchNode);
    }
  }

  return bestHit;
}

void BevelTool::beginDrag(const int initialSegments, const double initialRadius)
{
  m_dragging = true;
  m_dragSegments = std::clamp(initialSegments, MinSegments, MaxSegments);
  m_dragRadius = std::clamp(initialRadius, 0.0, 4096.0);
  clearPreview();
}

void BevelTool::updateDrag(const int segments, const double radius)
{
  if (!m_dragging)
  {
    return;
  }

  const int clampedSegs = std::clamp(segments, MinSegments, MaxSegments);
  const double clampedRad = std::clamp(radius, 0.0, 4096.0);
  m_dragSegments = clampedSegs;
  m_dragRadius = clampedRad;

  const double step = gridStep();
  const double effRad = effectiveBevelRadius(clampedRad, m_snapToGrid, step);
  const bool samePreviewParams =
    m_hasPreviewCacheKey && m_cachedPreviewSegments == clampedSegs
    && std::abs(m_cachedPreviewRadius - effRad) <= 1e-6
    && m_cachedPreviewSnap == m_snapToGrid
    && std::abs(m_cachedPreviewGridStep - step) <= 1e-6;
  if (!samePreviewParams)
  {
    updatePreview();
  }
  refreshViews();
}

bool BevelTool::commitPreview()
{
  if (!hasPreview())
  {
    clearPreview();
    refreshViews();
    return false;
  }

  auto& map = m_document.map();
  std::vector<std::pair<mdl::Node*, mdl::NodeContents>> updates;
  updates.reserve(m_previewBrushes.size() + m_previewPatches.size());

  for (auto& [origNode, previewNode] : m_previewBrushes)
  {
    if (origNode && previewNode)
    {
      updates.emplace_back(origNode, mdl::NodeContents{previewNode->brush()});
    }
  }
  for (auto& [origNode, previewNode] : m_previewPatches)
  {
    if (origNode && previewNode)
    {
      updates.emplace_back(origNode, mdl::NodeContents{previewNode->patch()});
    }
  }

  clearPreview();

  if (updates.empty())
  {
    refreshViews();
    return false;
  }

  auto transaction = mdl::Transaction{map, "Bevel Edges"};
  const bool ok = mdl::updateNodeContents(map, "Bevel Edges", std::move(updates));
  if (ok)
  {
    transaction.commit();
    m_selectedBrushEdges.clear();
    m_selectedPatchEdges.clear();
    selectionDidChangeNotifier();
  }
  else
  {
    transaction.cancel();
  }

  refreshViews();
  return ok;
}

bool BevelTool::endDrag()
{
  if (!m_dragging)
  {
    return false;
  }
  m_dragging = false;
  m_dragSegments = MinSegments;
  m_dragRadius = 0.0;
  return commitPreview();
}

void BevelTool::cancelDrag()
{
  m_dragging = false;
  m_dragSegments = MinSegments;
  m_dragRadius = 0.0;
  m_restorePreviewAfterMaterialChange = false;
  clearPreview();
  refreshViews();
}

bool BevelTool::applyPreloadedBevelToEdge(const BevelBrushEdge& edge)
{
  auto& map = m_document.map();
  const auto& selBrushes = map.selection().brushes;
  if (
    !edge.brushNode || std::ranges::find(selBrushes, edge.brushNode) == selBrushes.end()
    || edge.brushNode->locked())
  {
    return false;
  }

  if (m_radius <= 1e-4)
  {
    map.logger().info()
      << "Bevel: set a preloaded Radius > 0 before Shift+clicking an edge.";
    return false;
  }

  auto res = mdl::bevelBrushEdges(
    edge.brushNode->brush(),
    {edge.segment},
    m_segments,
    m_radius,
    m_snapToGrid,
    gridStep(),
    map.worldNode().mapFormat(),
    map.worldBounds(),
    pref(Preferences::UvLock));

  return std::move(res).visit(kdl::overload(
    [&](mdl::Brush beveledBrush) -> bool {
      clearPreview();
      auto transaction = mdl::Transaction{map, "Bevel Edge"};
      const bool ok = mdl::updateNodeContents(
        map,
        "Bevel Edge",
        {{edge.brushNode, mdl::NodeContents{std::move(beveledBrush)}}});
      if (ok)
      {
        transaction.commit();
        pruneInvalidSelections();
      }
      else
      {
        transaction.cancel();
      }
      refreshViews();
      return ok;
    },
    [&](const Error& e) -> bool {
      map.logger().warn() << "Bevel edge failed: " << e.msg;
      return false;
    }));
}

bool BevelTool::applyPreloadedBevelToPatchEdge(const BevelPatchEdge& edge)
{
  auto& map = m_document.map();
  const auto& selPatches = map.selection().patches;
  if (
    !edge.patchNode || std::ranges::find(selPatches, edge.patchNode) == selPatches.end()
    || edge.patchNode->locked())
  {
    return false;
  }

  if (m_radius <= 1e-4)
  {
    map.logger().info()
      << "Bevel: set a preloaded Radius > 0 before Shift+clicking an edge.";
    return false;
  }

  auto res = mdl::bevelPatchEdge(
    edge.patchNode->patch(),
    edge.side,
    m_segments,
    m_radius,
    m_snapToGrid,
    gridStep(),
    map.worldBounds());

  return std::move(res).visit(kdl::overload(
    [&](mdl::BezierPatch beveledPatch) -> bool {
      clearPreview();
      auto transaction = mdl::Transaction{map, "Bevel Edge"};
      const bool ok = mdl::updateNodeContents(
        map,
        "Bevel Edge",
        {{edge.patchNode, mdl::NodeContents{std::move(beveledPatch)}}});
      if (ok)
      {
        transaction.commit();
        const auto erased = std::erase_if(m_selectedPatchEdges, [&](const auto& entry) {
          return entry.patchNode == edge.patchNode && entry.side == edge.side;
        });
        if (erased > 0u)
        {
          selectionDidChangeNotifier();
        }
      }
      else
      {
        transaction.cancel();
      }
      refreshViews();
      return ok;
    },
    [&](const Error& e) -> bool {
      map.logger().warn() << "Bevel patch edge failed: " << e.msg;
      return false;
    }));
}

bool BevelTool::bevelAllEdges()
{
  auto& map = m_document.map();
  const auto& selection = map.selection();

  BevelAllSummary summary;
  if (m_radius <= 1e-4)
  {
    summary.message = "Set a Radius > 0 before beveling all edges.";
    m_lastBevelAllSummary = summary;
    map.logger().info() << "Bevel All Edges: " << summary.message;
    parametersDidChangeNotifier();
    return false;
  }

  std::vector<mdl::BrushNode*> unlockedBrushes;
  unlockedBrushes.reserve(selection.brushes.size());
  for (auto* brushNode : selection.brushes)
  {
    if (brushNode && !brushNode->locked())
    {
      unlockedBrushes.push_back(brushNode);
    }
  }

  summary.brushCount = unlockedBrushes.size();
  if (summary.brushCount == 0u)
  {
    summary.message = "Select one or more unlocked brushes first.";
    m_lastBevelAllSummary = summary;
    map.logger().info() << "Bevel All Edges: " << summary.message;
    parametersDidChangeNotifier();
    return false;
  }

  const auto busy = MapDocument::ScopedBusy{m_document};

  const auto mapFormat = map.worldNode().mapFormat();
  const auto& worldBounds = map.worldBounds();
  const double step = gridStep();
  const bool uvLock = pref(Preferences::UvLock);
  const int reqSegments = m_segments;
  const double reqRadius = m_radius;
  const bool snap = m_snapToGrid;

  std::vector<mdl::BevelAllBrushResult> results(unlockedBrushes.size());
  const auto evaluateRange = [&](const size_t begin, const size_t end) {
    for (size_t i = begin; i < end; ++i)
    {
      results[i] = mdl::bevelAllBrushEdges(
        unlockedBrushes[i]->brush(),
        reqSegments,
        reqRadius,
        snap,
        step,
        mapFormat,
        worldBounds,
        uvLock);
    }
  };

  if (unlockedBrushes.size() >= 16u)
  {
    const size_t workerCount =
      std::max<size_t>(1u, static_cast<size_t>(std::thread::hardware_concurrency()));
    const size_t chunkCount = std::min(unlockedBrushes.size(), workerCount * 2u);
    const size_t chunkSize = (unlockedBrushes.size() + chunkCount - 1u) / chunkCount;

    std::vector<std::function<int()>> tasks;
    tasks.reserve(chunkCount);
    for (size_t start = 0u; start < unlockedBrushes.size(); start += chunkSize)
    {
      const size_t end = std::min(unlockedBrushes.size(), start + chunkSize);
      tasks.emplace_back([&, start, end]() {
        evaluateRange(start, end);
        return 0;
      });
    }
    map.taskManager().run_tasks_and_wait(std::move(tasks));
  }
  else
  {
    evaluateRange(0u, unlockedBrushes.size());
  }

  std::vector<std::pair<mdl::Node*, mdl::NodeContents>> updates;
  updates.reserve(unlockedBrushes.size());

  for (size_t i = 0u; i < unlockedBrushes.size(); ++i)
  {
    auto& res = results[i];
    if (res.brush)
    {
      ++summary.beveledCount;
      if (res.status == mdl::BevelAllBrushStatus::Clamped)
      {
        ++summary.clampedCount;
      }
      updates.emplace_back(
        unlockedBrushes[i], mdl::NodeContents{std::move(*res.brush)});
    }
    else
    {
      ++summary.skippedCount;
    }
  }

  clearPreview();

  const bool hadUpdates = !updates.empty();
  bool ok = false;
  if (hadUpdates)
  {
    auto transaction = mdl::Transaction{map, "Bevel All Edges"};
    ok = mdl::updateNodeContents(map, "Bevel All Edges", std::move(updates));
    if (ok)
    {
      transaction.commit();
      m_selectedBrushEdges.clear();
      m_selectedPatchEdges.clear();
      selectionDidChangeNotifier();
    }
    else
    {
      transaction.cancel();
    }
  }

  if (ok)
  {
    const auto* brushWord = summary.beveledCount == 1u ? "brush" : "brushes";
    summary.message = fmt::format(
      "Beveled {} {} ({} reduced, {} skipped)",
      summary.beveledCount,
      brushWord,
      summary.clampedCount,
      summary.skippedCount);
    if (summary.clampedCount > 0u || summary.skippedCount > 0u)
    {
      map.logger().warn() << "Bevel All Edges: " << summary.message;
    }
    else
    {
      map.logger().info() << "Bevel All Edges: " << summary.message;
    }
  }
  else if (!hadUpdates)
  {
    summary.message = fmt::format(
      "Beveled 0 brushes (0 reduced, {} skipped)", summary.skippedCount);
    map.logger().warn() << "Bevel All Edges: " << summary.message;
  }
  else
  {
    summary.message = "Failed to apply Bevel All Edges.";
    map.logger().warn() << "Bevel All Edges: " << summary.message;
  }

  m_lastBevelAllSummary = std::move(summary);
  parametersDidChangeNotifier();
  refreshViews();
  return ok;
}

bool BevelTool::applyBevel()
{
  if (m_dragging || !hasSelectedEdges() || m_radius <= 1e-4)
  {
    return false;
  }
  updatePreview();
  return commitPreview();
}

bool BevelTool::cancel()
{
  if (!active())
  {
    return false;
  }
  if (m_dragging)
  {
    cancelDrag();
    return true;
  }
  if (hasPreview() || m_previewFailed || hasSelectedEdges())
  {
    clearSelection();
    return true;
  }
  return false;
}

bool BevelTool::hasPreview() const
{
  return !m_previewBrushes.empty() || !m_previewPatches.empty();
}

bool BevelTool::hideOriginalSelectionForPreview() const
{
  if (!hasPreview())
  {
    return false;
  }
  const auto& selection = m_document.map().selection();
  return selection.hasOnlyGeometryNodes()
         && (selection.brushes.size() + selection.patches.size()) <= 256u;
}

void BevelTool::clearPreview()
{
  m_brushRenderer->clear();
  m_patchRenderer->clear();
  m_peerBrushRenderer->clear();
  m_peerPatchRenderer->clear();
  m_hasPeerBrushes = false;
  m_hasPeerPatches = false;
  m_previewBrushes.clear();
  m_previewPatches.clear();
  m_previewSegments = MinSegments;
  m_previewRadius = 0.0;
  m_previewFailed = false;
  m_hasPreviewCacheKey = false;
}

void BevelTool::updatePreview()
{
  clearPreview();
  ++m_previewRevision;

  const int segs = activeSegments();
  const double rad = activeRadius();
  const double step = gridStep();
  const double effRad = effectiveBevelRadius(rad, m_snapToGrid, step);

  m_hasPreviewCacheKey = true;
  m_cachedPreviewSegments = segs;
  m_cachedPreviewRadius = effRad;
  m_cachedPreviewSnap = m_snapToGrid;
  m_cachedPreviewGridStep = step;

  if (!hasSelectedEdges() || effRad <= 1e-4)
  {
    return;
  }

  auto& map = m_document.map();
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& worldBounds = map.worldBounds();
  const bool uvLock = pref(Preferences::UvLock);

  bool hasBuiltBrush = false;
  int builtBrushSegments = segs;
  double builtBrushRadius = effRad;

  // Group brush edges per brush node
  std::unordered_map<mdl::BrushNode*, std::vector<vm::segment3d>> brushEdgeMap;
  for (const auto& entry : m_selectedBrushEdges)
  {
    if (entry.brushNode)
    {
      brushEdgeMap[entry.brushNode].push_back(entry.segment);
    }
  }

  for (const auto& [brushNode, edges] : brushEdgeMap)
  {
    mdl::bevelBrushEdgesDetailed(
      brushNode->brush(),
      edges,
      segs,
      rad,
      m_snapToGrid,
      step,
      mapFormat,
      worldBounds,
      uvLock)
      | kdl::transform([&](mdl::BevelBrushResult result) {
          if (!hasBuiltBrush)
          {
            builtBrushSegments = result.usedSegments;
            builtBrushRadius = result.usedRadius;
            hasBuiltBrush = true;
          }
          else
          {
            builtBrushSegments = std::min(builtBrushSegments, result.usedSegments);
            builtBrushRadius = std::min(builtBrushRadius, result.usedRadius);
          }
          for (auto& face : result.brush.faces())
          {
            if (face.material() == nullptr)
            {
              if (auto* material = map.materialManager().material(face.materialName()))
              {
                face.setMaterial(material);
              }
            }
          }
          auto previewNode = std::make_unique<mdl::BrushNode>(std::move(result.brush));
          m_brushRenderer->addBrush(*previewNode);
          m_previewBrushes.emplace_back(brushNode, std::move(previewNode));
        })
      | kdl::transform_error([](const Error&) {});
  }

  // Group patch edges per patch node and apply sequentially
  std::unordered_map<mdl::PatchNode*, std::vector<mdl::PatchEdgeSide>> patchEdgeMap;
  for (const auto& entry : m_selectedPatchEdges)
  {
    if (entry.patchNode)
    {
      patchEdgeMap[entry.patchNode].push_back(entry.side);
    }
  }

  for (const auto& [patchNode, sides] : patchEdgeMap)
  {
    mdl::BezierPatch currentPatch = patchNode->patch();
    bool modified = false;
    for (const auto side : sides)
    {
      const auto res = mdl::bevelPatchEdge(
        currentPatch, side, segs, rad, m_snapToGrid, step, worldBounds);
      if (res.is_success())
      {
        currentPatch = res.value();
        modified = true;
      }
    }
    if (modified)
    {
      if (currentPatch.material() == nullptr)
      {
        if (auto* material = map.materialManager().material(currentPatch.materialName()))
        {
          currentPatch.setMaterial(material);
        }
      }
      auto previewNode = std::make_unique<mdl::PatchNode>(std::move(currentPatch));
      m_patchRenderer->addPatch(*previewNode);
      m_previewPatches.emplace_back(patchNode, std::move(previewNode));
    }
  }

  if (hasBuiltBrush)
  {
    m_previewSegments = builtBrushSegments;
    m_previewRadius = builtBrushRadius;
  }
  else if (!m_previewPatches.empty())
  {
    m_previewSegments = segs;
    m_previewRadius = effRad;
  }
  else
  {
    m_previewFailed = true;
  }

  m_peerBrushRenderer->clear();
  m_peerPatchRenderer->clear();
  m_hasPeerBrushes = false;
  m_hasPeerPatches = false;

  if (hideOriginalSelectionForPreview())
  {
    std::unordered_set<const mdl::BrushNode*> beveledBrushes;
    for (const auto& [orig, prev] : m_previewBrushes)
    {
      beveledBrushes.insert(orig);
    }
    std::unordered_set<const mdl::PatchNode*> beveledPatches;
    for (const auto& [orig, prev] : m_previewPatches)
    {
      beveledPatches.insert(orig);
    }

    const auto& selection = m_document.map().selection();
    for (const auto* b : selection.brushes)
    {
      if (b && !beveledBrushes.contains(b))
      {
        m_peerBrushRenderer->addBrush(*b);
        m_hasPeerBrushes = true;
      }
    }
    for (const auto* p : selection.patches)
    {
      if (p && !beveledPatches.contains(p))
      {
        m_peerPatchRenderer->addPatch(*p);
        m_hasPeerPatches = true;
      }
    }
  }
}

void BevelTool::render(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult) const
{
  if (hasPreview())
  {
    // If hiding selection for clean preview, also render any unmodified selected peers
    if (hideOriginalSelectionForPreview())
    {
      if (m_hasPeerBrushes)
      {
        m_peerBrushRenderer->setFaceColor(pref(Preferences::FaceColor));
        m_peerBrushRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
        m_peerBrushRenderer->setShowEdges(true);
        m_peerBrushRenderer->setTint(true);
        m_peerBrushRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
        m_peerBrushRenderer->render(renderContext, renderBatch);
      }

      if (m_hasPeerPatches)
      {
        m_peerPatchRenderer->setDefaultColor(pref(Preferences::FaceColor));
        m_peerPatchRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
        m_peerPatchRenderer->setShowEdges(true);
        m_peerPatchRenderer->setTint(true);
        m_peerPatchRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
        m_peerPatchRenderer->renderOpaque(renderContext, renderBatch);
        m_peerPatchRenderer->renderTransparent(renderContext, renderBatch);
      }
    }

    if (!m_previewBrushes.empty())
    {
      m_brushRenderer->setFaceColor(pref(Preferences::FaceColor));
      m_brushRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
      m_brushRenderer->setShowEdges(true);
      m_brushRenderer->setShowOccludedEdges(true);
      m_brushRenderer->setOccludedEdgeColor(RgbaF{
        pref(Preferences::SelectedEdgeColor).to<RgbF>(),
        pref(Preferences::OccludedSelectedEdgeAlpha)});
      m_brushRenderer->setTint(true);
      m_brushRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
      m_brushRenderer->render(renderContext, renderBatch);
    }

    if (!m_previewPatches.empty())
    {
      m_patchRenderer->setDefaultColor(pref(Preferences::FaceColor));
      m_patchRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
      m_patchRenderer->setShowEdges(true);
      m_patchRenderer->setShowOccludedEdges(true);
      m_patchRenderer->setOccludedEdgeColor(RgbaF{
        pref(Preferences::SelectedEdgeColor).to<RgbF>(),
        pref(Preferences::OccludedSelectedEdgeAlpha)});
      m_patchRenderer->setTint(true);
      m_patchRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
      m_patchRenderer->renderOpaque(renderContext, renderBatch);
      m_patchRenderer->renderTransparent(renderContext, renderBatch);
    }
  }

  auto renderService = render::RenderService{renderContext, renderBatch};

  if (!hasPreview())
  {
    // Draw unselected candidate edges lightly and selected edges bright yellow/red
    renderService.setShowOccludedObjectsTransparent();
    renderService.setLineWidth(3.0f);
    renderService.setForegroundColor(pref(Preferences::HandleColor));
    for (const auto& entry : m_selectedBrushEdges)
    {
      renderService.renderLine(
        vm::vec3f{entry.segment.start()}, vm::vec3f{entry.segment.end()});
      if (isEndOnIn2D(renderContext, entry.segment))
      {
        renderService.renderHandle(vm::vec3f{entry.segment.center()});
      }
    }

    for (const auto& entry : m_selectedPatchEdges)
    {
      if (!entry.patchNode)
      {
        continue;
      }
      for (const auto& edgeInfo : cachedPatchOuterEdges(*entry.patchNode))
      {
        if (edgeInfo.side == entry.side && edgeInfo.polyline.size() >= 2u)
        {
          std::vector<vm::vec3f> strip;
          strip.reserve(edgeInfo.polyline.size());
          for (const auto& pt : edgeInfo.polyline)
          {
            strip.emplace_back(pt);
          }
          renderService.renderLineStrip(strip);
        }
      }
    }

    // Highlight hovered edge under cursor
    using namespace mdl::HitFilters;
    if (
      !m_dragging
      && pickResult.first(type(BrushEdgeHitType | PatchEdgeHitType)).isMatch())
    {
      const auto& hit = pickResult.first(type(BrushEdgeHitType | PatchEdgeHitType));
      renderService.setLineWidth(4.0f);
      renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
      if (hit.hasType(BrushEdgeHitType))
      {
        const auto& edgeData = hit.target<BevelBrushEdge>();
        renderService.renderLine(
          vm::vec3f{edgeData.segment.start()}, vm::vec3f{edgeData.segment.end()});
        if (isEndOnIn2D(renderContext, edgeData.segment))
        {
          renderService.renderHandleHighlight(vm::vec3f{edgeData.segment.center()});
        }
      }
      else if (hit.hasType(PatchEdgeHitType))
      {
        const auto& patchData = hit.target<BevelPatchEdge>();
        if (patchData.patchNode)
        {
          for (const auto& edgeInfo : cachedPatchOuterEdges(*patchData.patchNode))
          {
            if (edgeInfo.side == patchData.side && edgeInfo.polyline.size() >= 2u)
            {
              std::vector<vm::vec3f> strip;
              strip.reserve(edgeInfo.polyline.size());
              for (const auto& pt : edgeInfo.polyline)
              {
                strip.emplace_back(pt);
              }
              renderService.renderLineStrip(strip);
            }
          }
        }
      }
    }
  }

  if (!m_dragging && hasPreview())
  {
    renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    renderService.renderHeadsUp(fmt::format(
      "Bevel: {} steps | Radius: {:.1f} u{} | Drag edge to pull (Wheel = steps), "
      "Shift+Click = apply preset",
      previewSegments(),
      previewRadius(),
      m_snapToGrid ? " [Grid]" : ""));
  }
  else if (!m_dragging && m_previewFailed)
  {
    renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    renderService.renderHeadsUp("Bevel: no bevel here");
  }
}

const std::vector<mdl::PatchOuterEdgeInfo>& BevelTool::cachedPatchOuterEdges(
  const mdl::PatchNode& patchNode) const
{
  const auto it = m_patchOuterEdgeCache.find(&patchNode);
  if (it != m_patchOuterEdgeCache.end())
  {
    return it->second;
  }
  const auto inserted =
    m_patchOuterEdgeCache.emplace(&patchNode, mdl::openPatchOuterEdges(patchNode)).first;
  return inserted->second;
}

void BevelTool::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect(
    this, &BevelTool::documentWasLoaded);
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    this, &BevelTool::selectionDidChange);
  m_notifierConnection += m_document.nodesWillBeRemovedNotifier.connect(
    this, &BevelTool::nodesWillBeRemoved);
  m_notifierConnection += m_document.nodesDidChangeNotifier.connect(
    this, &BevelTool::nodesDidChange);
  m_notifierConnection += m_document.nodeLockingDidChangeNotifier.connect(
    this, &BevelTool::nodeStateDidChange);
  m_notifierConnection += m_document.nodeVisibilityDidChangeNotifier.connect(
    this, &BevelTool::nodeStateDidChange);
  m_notifierConnection += m_document.editorContextDidChangeNotifier.connect(
    this, &BevelTool::editorContextDidChange);
  m_notifierConnection += m_document.materialCollectionsWillChangeNotifier.connect(
    this, &BevelTool::materialCollectionsWillChange);
  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect(
    this, &BevelTool::materialCollectionsDidChange);
  m_notifierConnection +=
    m_document.gridDidChangeNotifier.connect(this, &BevelTool::gridDidChange);
}

void BevelTool::documentWasLoaded()
{
  m_dragging = false;
  m_dragSegments = MinSegments;
  m_dragRadius = 0.0;
  m_lastBevelAllSummary = {};
  m_restorePreviewAfterMaterialChange = false;
  m_patchOuterEdgeCache.clear();
  m_selectedPatchTree.reset();
  clearSelection();
}

void BevelTool::selectionDidChange(const mdl::SelectionChange&)
{
  m_patchOuterEdgeCache.clear();
  m_selectedPatchTree.reset();
  if (!m_dragging)
  {
    const bool hadStatus = !m_lastBevelAllSummary.message.empty();
    m_lastBevelAllSummary = {};
    clearPreview();
    pruneInvalidSelections();
    if (hadStatus)
    {
      parametersDidChangeNotifier();
    }
    refreshViews();
  }
}

void BevelTool::nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes)
{
  m_patchOuterEdgeCache.clear();
  m_selectedPatchTree.reset();
  std::unordered_set<const mdl::Node*> removed{nodes.begin(), nodes.end()};
  const auto erasedBrushes = std::erase_if(m_selectedBrushEdges, [&](const auto& entry) {
    return !entry.brushNode || removed.contains(entry.brushNode)
           || entry.brushNode->isDescendantOf(nodes);
  });
  const auto erasedPatches = std::erase_if(m_selectedPatchEdges, [&](const auto& entry) {
    return !entry.patchNode || removed.contains(entry.patchNode)
           || entry.patchNode->isDescendantOf(nodes);
  });
  if (erasedBrushes > 0u || erasedPatches > 0u)
  {
    selectionDidChangeNotifier();
  }
  if (m_dragging)
  {
    cancelDrag();
  }
  else
  {
    clearPreview();
    refreshViews();
  }
}

void BevelTool::nodeStateDidChange(const std::vector<mdl::Node*>&)
{
  m_patchOuterEdgeCache.clear();
  m_selectedPatchTree.reset();
  if (!m_dragging)
  {
    clearPreview();
    pruneInvalidSelections();
    refreshViews();
  }
}

void BevelTool::editorContextDidChange()
{
  m_patchOuterEdgeCache.clear();
  m_selectedPatchTree.reset();
  if (!m_dragging)
  {
    clearPreview();
    pruneInvalidSelections();
    refreshViews();
  }
}

void BevelTool::nodesDidChange(const std::vector<mdl::Node*>& nodes)
{
  m_patchOuterEdgeCache.clear();
  m_selectedPatchTree.reset();
  if (m_dragging)
  {
    cancelDrag();
    pruneInvalidSelections();
    return;
  }

  const bool hadPreview = hasPreview() || m_previewFailed;
  if (!hasSelectedEdges() && !hadPreview)
  {
    return;
  }

  std::unordered_set<const mdl::Node*> changed{nodes.begin(), nodes.end()};
  const auto affectsNode = [&](const mdl::Node* node) {
    return !node || changed.contains(node) || node->isDescendantOf(nodes);
  };

  const bool affectsSelection =
    std::ranges::any_of(
      m_selectedBrushEdges,
      [&](const auto& entry) { return affectsNode(entry.brushNode); })
    || std::ranges::any_of(
      m_selectedPatchEdges,
      [&](const auto& entry) { return affectsNode(entry.patchNode); })
    || std::ranges::any_of(
      m_previewBrushes,
      [&](const auto& entry) { return affectsNode(entry.first); })
    || std::ranges::any_of(
      m_previewPatches, [&](const auto& entry) { return affectsNode(entry.first); });

  if (!affectsSelection)
  {
    return;
  }

  clearPreview();
  pruneInvalidSelections();
  if (hadPreview && hasSelectedEdges())
  {
    updatePreview();
  }
  refreshViews();
}

void BevelTool::materialCollectionsWillChange()
{
  m_restorePreviewAfterMaterialChange = m_dragging || hasPreview() || m_previewFailed;
  clearPreview();
}

void BevelTool::materialCollectionsDidChange()
{
  const bool restorePreview =
    std::exchange(m_restorePreviewAfterMaterialChange, false);
  if (restorePreview && (m_dragging || hasSelectedEdges()))
  {
    updatePreview();
    refreshViews();
  }
}

void BevelTool::gridDidChange()
{
  if (m_snapToGrid && (m_dragging || hasPreview() || m_previewFailed))
  {
    updatePreview();
    refreshViews();
  }
}

void BevelTool::pruneInvalidSelections()
{
  const auto& selection = m_document.map().selection();
  std::unordered_set<const mdl::BrushNode*> selBrushes{
    selection.brushes.begin(), selection.brushes.end()};
  std::unordered_set<const mdl::PatchNode*> selPatches{
    selection.patches.begin(), selection.patches.end()};

  const auto erasedBrushes = std::erase_if(m_selectedBrushEdges, [&](const auto& entry) {
    return !entry.brushNode || !selBrushes.contains(entry.brushNode)
           || !entry.brushNode->brush().hasEdge(entry.segment, 0.05);
  });
  const auto erasedPatches = std::erase_if(m_selectedPatchEdges, [&](const auto& entry) {
    if (!entry.patchNode || !selPatches.contains(entry.patchNode))
    {
      return true;
    }
    const auto& outerEdges = cachedPatchOuterEdges(*entry.patchNode);
    return std::ranges::none_of(
      outerEdges, [&](const auto& info) { return info.side == entry.side; });
  });

  if (erasedBrushes > 0u || erasedPatches > 0u)
  {
    selectionDidChangeNotifier();
  }
}

} // namespace tb::ui

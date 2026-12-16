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

#include "ui/SweepTool.h"

#include "base/Color.h"
#include "base/Error.h"
#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "gl/MaterialManager.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/UvCoordSystem.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/Node.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/BrushRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "ui/MapDocument.h"

#include "kd/flat_map.h"

#include "vm/bbox.h"
#include "vm/intersection.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>
#include <utility>
#include <variant>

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

std::vector<vm::vec3d> facePolygonCcw(const mdl::BrushFace& face)
{
  auto verts = face.vertexPositions();
  if (verts.size() < 3u)
  {
    return verts;
  }
  const vm::vec3d normal = vm::normalize(face.normal());
  double signedDoubleArea = 0.0;
  for (size_t i = 1u; i + 1u < verts.size(); ++i)
  {
    signedDoubleArea +=
      vm::dot(vm::cross(verts[i] - verts[0], verts[i + 1u] - verts[0]), normal);
  }
  if (signedDoubleArea < 0.0)
  {
    std::reverse(verts.begin(), verts.end());
  }
  return verts;
}

std::optional<size_t> findEdgeIndexInPolygon(
  const std::vector<vm::vec3d>& poly, const vm::segment3d& seg)
{
  const size_t m = poly.size();
  for (size_t i = 0u; i < m; ++i)
  {
    const vm::segment3d faceSeg{poly[i], poly[(i + 1u) % m]};
    if (segmentsMatch(faceSeg, seg))
    {
      return i;
    }
  }
  return std::nullopt;
}

bool faceContainsSegment(const mdl::BrushFace& face, const vm::segment3d& seg)
{
  const auto verts = face.vertexPositions();
  return findEdgeIndexInPolygon(verts, seg).has_value();
}

std::vector<size_t> findCommonFaceIndices(
  const mdl::Brush& brush, const std::vector<vm::segment3d>& segments)
{
  std::vector<size_t> result;
  if (segments.empty())
  {
    return result;
  }

  for (size_t fi = 0u; fi < brush.faceCount(); ++fi)
  {
    const auto& face = brush.face(fi);
    const bool allOnFace = std::ranges::all_of(
      segments, [&](const auto& seg) { return faceContainsSegment(face, seg); });
    if (allOnFace)
    {
      result.push_back(fi);
    }
  }
  return result;
}

std::optional<vm::segment3d> findSharedEdgeBetweenFaces(
  const mdl::BrushFace& faceA, const mdl::BrushFace& faceB)
{
  const auto vertsA = faceA.vertexPositions();
  const size_t m = vertsA.size();
  for (size_t i = 0u; i < m; ++i)
  {
    const vm::segment3d seg{vertsA[i], vertsA[(i + 1u) % m]};
    if (faceContainsSegment(faceB, seg))
    {
      return canonicalizeSegment(seg);
    }
  }
  return std::nullopt;
}

std::string formatMetric(const double v)
{
  const double rounded = std::round(v);
  if (std::abs(v - rounded) < 0.05)
  {
    return fmt::format("{}", static_cast<long long>(rounded));
  }
  return fmt::format("{:.1f}", v);
}

} // namespace

const mdl::HitType::Type SweepTool::BrushEdgeHitType = mdl::HitType::freeType();

SweepTool::SweepTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
  , m_brushRenderer{std::make_unique<render::BrushRenderer>()}
{
}

SweepTool::~SweepTool()
{
  clearPreview();
}

bool SweepTool::doActivate()
{
  connectObservers();
  m_dragging = false;
  m_dragAcross = 0.0;
  m_dragLift = 0.0;
  m_dragRollNotches = 0;
  m_dragRollAngle = 0.0;
  m_dragSourceBrush = nullptr;
  m_dragFaceIndex.reset();
  m_dragGrabbedEdge.reset();
  m_lastResult.reset();
  m_dragSweepKind.reset();
  m_builderDroppedCount = 0u;
  m_lastErrorMessage.clear();
  m_restorePreviewAfterMaterialChange = false;
  clearPreview();
  pruneInvalidSelections();
  refreshViews();
  return true;
}

bool SweepTool::doDeactivate()
{
  m_notifierConnection.disconnect();
  m_dragging = false;
  m_dragAcross = 0.0;
  m_dragLift = 0.0;
  m_dragRollNotches = 0;
  m_dragRollAngle = 0.0;
  m_dragSourceBrush = nullptr;
  m_dragFaceIndex.reset();
  m_dragGrabbedEdge.reset();
  m_lastResult.reset();
  m_dragSweepKind.reset();
  m_builderDroppedCount = 0u;
  m_lastErrorMessage.clear();
  m_restorePreviewAfterMaterialChange = false;
  clearPreview();
  m_selectedEdges.clear();
  m_selectedEdgeTracks.clear();
  m_sharedFace.reset();
  refreshViews();
  return true;
}

const mdl::Grid& SweepTool::grid() const
{
  return m_document.map().grid();
}

double SweepTool::gridStep() const
{
  return mdl::Grid::actualSize(m_document.map().grid().size());
}

const vm::bbox3d& SweepTool::worldBounds() const
{
  return m_document.map().worldBounds();
}

int SweepTool::steps() const
{
  return m_steps;
}

void SweepTool::setSteps(const int steps)
{
  const int clamped = std::clamp(steps, MinSteps, MaxSteps);
  if (m_steps != clamped)
  {
    m_steps = clamped;
    if (m_dragging)
    {
      updatePreview();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

double SweepTool::arcTurnAngle() const
{
  return m_arcTurnAngle;
}

void SweepTool::setArcTurnAngle(const double degrees)
{
  const double clamped = std::clamp(degrees, MinArcTurnAngle, MaxArcTurnAngle);
  if (std::abs(m_arcTurnAngle - clamped) > 1e-9)
  {
    m_arcTurnAngle = clamped;
    if (m_dragging)
    {
      const auto nextKey = currentPreviewKey();
      const bool unchanged =
        m_builtPreviewKey && std::abs(m_builtPreviewKey->across - nextKey.across) <= 1e-9
        && std::abs(m_builtPreviewKey->lift - nextKey.lift) <= 1e-9
        && m_builtPreviewKey->rollNotches == nextKey.rollNotches
        && std::abs(m_builtPreviewKey->rollAngle - nextKey.rollAngle) <= 1e-9
        && m_builtPreviewKey->steps == nextKey.steps
        && std::abs(m_builtPreviewKey->arcTurnAngle - nextKey.arcTurnAngle) <= 1e-9
        && std::abs(m_builtPreviewKey->pitchAngle - nextKey.pitchAngle) <= 1e-9
        && m_builtPreviewKey->snapToGrid == nextKey.snapToGrid
        && std::abs(m_builtPreviewKey->gridSize - nextKey.gridSize) <= 1e-9
        && m_builtPreviewKey->faceIndex == nextKey.faceIndex;
      if (!unchanged)
      {
        updatePreview();
      }
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

double SweepTool::pitchAngle() const
{
  return m_pitchAngle;
}

void SweepTool::setPitchAngle(const double degrees)
{
  const double clamped = std::clamp(degrees, MinPitchAngle, MaxPitchAngle);
  if (std::abs(m_pitchAngle - clamped) > 1e-9)
  {
    m_pitchAngle = clamped;
    if (m_dragging)
    {
      updatePreview();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool SweepTool::snapToGrid() const
{
  return m_snapToGrid;
}

void SweepTool::setSnapToGrid(const bool snapToGrid)
{
  if (m_snapToGrid != snapToGrid)
  {
    m_snapToGrid = snapToGrid;
    if (m_dragging)
    {
      updatePreview();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool SweepTool::dragging() const
{
  return m_dragging;
}

double SweepTool::dragAcross() const
{
  return m_dragAcross;
}

double SweepTool::dragLift() const
{
  return m_dragLift;
}

int SweepTool::dragRollNotches() const
{
  return m_dragRollNotches;
}

const std::optional<mdl::EdgeSweepResult>& SweepTool::lastResult() const
{
  return m_lastResult;
}

size_t SweepTool::totalDroppedCount() const
{
  const size_t geomDropped = m_lastResult ? m_lastResult->dropped : 0u;
  return geomDropped + m_builderDroppedCount;
}

std::string SweepTool::dragStatusText() const
{
  if (!m_lastResult)
  {
    return {};
  }

  const auto& res = *m_lastResult;
  const int deg = static_cast<int>(std::lround(vm::to_degrees(res.angle)));
  std::string text;

  switch (res.kind)
  {
  case mdl::EdgeSweepKind::Bend:
    text = fmt::format("Bend {} deg", deg);
    if (res.radius > 1e-6)
    {
      text += fmt::format(" r {}", formatMetric(res.radius));
    }
    if (res.height > 1e-6)
    {
      text += fmt::format(" h {}", formatMetric(res.height));
    }
    if (res.straight > 1e-6)
    {
      text += fmt::format(" +{}", formatMetric(res.straight));
    }
    break;
  case mdl::EdgeSweepKind::Fold:
    text = fmt::format("Fold {} deg", deg);
    if (res.height > 1e-6)
    {
      text += fmt::format(" h {}", formatMetric(res.height));
    }
    break;
  case mdl::EdgeSweepKind::Dome:
    text = fmt::format("Dome {} deg", deg);
    if (res.height > 1e-6)
    {
      text += fmt::format(" h {}", formatMetric(res.height));
    }
    break;
  }

  const size_t dropped = totalDroppedCount();
  if (dropped > 0u)
  {
    text += fmt::format(" ({} dropped)", dropped);
  }
  return text;
}

std::string SweepTool::dragParamsText() const
{
  return fmt::format(
    "Arc: {} deg  Pitch: {} deg  Steps: {}{}",
    static_cast<int>(std::lround(m_arcTurnAngle)),
    static_cast<int>(std::lround(m_pitchAngle)),
    m_steps,
    m_snapToGrid ? " [Grid]" : "");
}

bool SweepTool::hasSelectedEdges() const
{
  return !m_selectedEdges.empty();
}

size_t SweepTool::selectedEdgeCount() const
{
  return m_selectedEdges.size();
}

const std::vector<SweepBrushEdge>& SweepTool::selectedEdges() const
{
  return m_selectedEdges;
}

const std::optional<SweepSharedFace>& SweepTool::sharedFace() const
{
  return m_sharedFace;
}

bool SweepTool::isEdgeSelected(
  mdl::BrushNode* brushNode, const vm::segment3d& segment) const
{
  return std::ranges::any_of(m_selectedEdges, [&](const auto& entry) {
    return entry.brushNode == brushNode && segmentsMatch(entry.segment, segment);
  });
}

void SweepTool::selectEdge(
  mdl::BrushNode* brushNode, const vm::segment3d& segment, const bool toggle)
{
  if (!brushNode)
  {
    return;
  }

  const vm::segment3d canon = canonicalizeSegment(segment);
  if (!toggle)
  {
    m_selectedEdges.clear();
    m_selectedEdges.push_back(SweepBrushEdge{brushNode, canon});
  }
  else
  {
    const auto it = std::ranges::find_if(m_selectedEdges, [&](const auto& entry) {
      return entry.brushNode == brushNode && segmentsMatch(entry.segment, canon);
    });
    if (it != m_selectedEdges.end())
    {
      m_selectedEdges.erase(it);
    }
    else if (m_selectedEdges.empty())
    {
      m_selectedEdges.push_back(SweepBrushEdge{brushNode, canon});
    }
    else if (m_selectedEdges.front().brushNode != brushNode)
    {
      m_selectedEdges.clear();
      m_selectedEdges.push_back(SweepBrushEdge{brushNode, canon});
    }
    else
    {
      std::vector<vm::segment3d> candidateSegments;
      candidateSegments.reserve(m_selectedEdges.size() + 1u);
      for (const auto& entry : m_selectedEdges)
      {
        candidateSegments.push_back(entry.segment);
      }
      candidateSegments.push_back(canon);

      const auto commonFaces =
        findCommonFaceIndices(brushNode->brush(), candidateSegments);
      if (!commonFaces.empty())
      {
        m_selectedEdges.push_back(SweepBrushEdge{brushNode, canon});
      }
      else
      {
        // Ctrl+click on an edge sharing no face with the current selection replaces it.
        m_selectedEdges.clear();
        m_selectedEdges.push_back(SweepBrushEdge{brushNode, canon});
      }
    }
  }

  recomputeSharedFace();
  rebuildEdgeTracks();
  selectionDidChangeNotifier();
  refreshViews();
}

void SweepTool::clearSelection()
{
  if (!hasSelectedEdges() && !hasPreview())
  {
    return;
  }
  m_selectedEdges.clear();
  m_selectedEdgeTracks.clear();
  m_sharedFace.reset();
  clearPreview();
  selectionDidChangeNotifier();
  refreshViews();
}

std::optional<mdl::Hit> SweepTool::pickEdge(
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
      if (
        const auto rayDist =
          pickSegmentWith2DFallback(pickRay, camera, seg, handleRadius))
      {
        if (*rayDist < bestRayDist)
        {
          bestRayDist = *rayDist;
          const vm::vec3d hitPt = vm::point_at_distance(pickRay, *rayDist);
          bestHit = mdl::Hit{
            BrushEdgeHitType,
            *rayDist,
            hitPt,
            SweepBrushEdge{brushNode, canonicalizeSegment(seg)}};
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

  return bestHit;
}

std::optional<mdl::EdgeSweepInput> SweepTool::buildSweepInput(
  mdl::BrushNode* brushNode,
  const size_t faceIndex,
  const SweepBrushEdge& grabbedEdge) const
{
  if (!brushNode || faceIndex >= brushNode->brush().faceCount())
  {
    return std::nullopt;
  }

  const auto& face = brushNode->brush().face(faceIndex);
  auto poly = facePolygonCcw(face);
  if (poly.size() < 3u)
  {
    return std::nullopt;
  }

  std::vector<size_t> edgeIndices;
  edgeIndices.reserve(m_selectedEdges.size());
  for (const auto& entry : m_selectedEdges)
  {
    if (entry.brushNode != brushNode)
    {
      return std::nullopt;
    }
    const auto idx = findEdgeIndexInPolygon(poly, entry.segment);
    if (!idx)
    {
      return std::nullopt;
    }
    if (std::ranges::find(edgeIndices, *idx) == edgeIndices.end())
    {
      edgeIndices.push_back(*idx);
    }
  }

  if (edgeIndices.empty())
  {
    return std::nullopt;
  }

  const auto grabbedIdx = findEdgeIndexInPolygon(poly, grabbedEdge.segment);
  const size_t resolvedGrabbed =
    grabbedIdx && std::ranges::find(edgeIndices, *grabbedIdx) != edgeIndices.end()
      ? *grabbedIdx
      : edgeIndices.front();

  return mdl::EdgeSweepInput{
    std::move(poly),
    vm::normalize(face.normal()),
    std::move(edgeIndices),
    resolvedGrabbed,
  };
}

void SweepTool::beginDrag(
  const SweepBrushEdge& grabbedEdge, const std::optional<size_t> resolvedFaceIndex)
{
  m_dragging = true;
  m_dragAcross = 0.0;
  m_dragLift = 0.0;
  m_dragRollNotches = 0;
  m_dragRollAngle = 0.0;
  m_dragSourceBrush = grabbedEdge.brushNode;
  m_dragFaceIndex = resolvedFaceIndex;
  m_dragGrabbedEdge = grabbedEdge;
  m_lastResult.reset();
  m_dragSweepKind.reset();
  m_builderDroppedCount = 0u;
  m_lastErrorMessage.clear();
  m_restorePreviewAfterMaterialChange = false;
  clearPreview();
}

void SweepTool::setDragFaceIndex(const size_t faceIndex)
{
  m_dragFaceIndex = faceIndex;
  m_dragSweepKind.reset();
  m_builtPreviewKey.reset();
}

void SweepTool::updateDrag(
  const double across,
  const double lift,
  const int rollNotches,
  const double rollAngle)
{
  if (!m_dragging)
  {
    return;
  }
  m_dragAcross = std::max(0.0, across);
  m_dragLift = std::max(0.0, lift);
  m_dragRollNotches = rollNotches;
  m_dragRollAngle = rollAngle;

  const auto nextKey = currentPreviewKey();
  const bool unchanged =
    m_builtPreviewKey && std::abs(m_builtPreviewKey->across - nextKey.across) <= 1e-9
    && std::abs(m_builtPreviewKey->lift - nextKey.lift) <= 1e-9
    && m_builtPreviewKey->rollNotches == nextKey.rollNotches
    && std::abs(m_builtPreviewKey->rollAngle - nextKey.rollAngle) <= 1e-9
    && m_builtPreviewKey->steps == nextKey.steps
    && std::abs(m_builtPreviewKey->arcTurnAngle - nextKey.arcTurnAngle) <= 1e-9
    && std::abs(m_builtPreviewKey->pitchAngle - nextKey.pitchAngle) <= 1e-9
    && m_builtPreviewKey->snapToGrid == nextKey.snapToGrid
    && std::abs(m_builtPreviewKey->gridSize - nextKey.gridSize) <= 1e-9
    && m_builtPreviewKey->faceIndex == nextKey.faceIndex;

  if (!unchanged)
  {
    updatePreview();
  }
  refreshViews();
}

bool SweepTool::endDrag()
{
  auto* sourceBrush = m_dragSourceBrush;
  m_dragging = false;
  m_dragAcross = 0.0;
  m_dragLift = 0.0;
  m_dragRollNotches = 0;
  m_dragRollAngle = 0.0;
  m_dragSourceBrush = nullptr;
  m_dragFaceIndex.reset();
  m_dragGrabbedEdge.reset();
  m_lastResult.reset();
  m_dragSweepKind.reset();
  m_builderDroppedCount = 0u;
  m_lastErrorMessage.clear();
  m_restorePreviewAfterMaterialChange = false;

  if (m_previewBrushes.empty())
  {
    clearPreview();
    refreshViews();
    return false;
  }

  // Clear renderer before releasing preview nodes to avoid dangling brush pointers.
  m_brushRenderer->clear();
  auto committedNodes = std::move(m_previewBrushes);
  m_previewBrushes.clear();
  m_builtPreviewKey.reset();

  auto& map = m_document.map();
  mdl::Node* parent = nullptr;
  if (
    sourceBrush && sourceBrush->parent()
    && (sourceBrush->parent() == &map.worldNode()
        || sourceBrush->parent()->isDescendantOf(map.worldNode())))
  {
    parent = sourceBrush->parent();
  }
  else
  {
    parent = &mdl::parentForNodes(map);
  }

  std::vector<mdl::Node*> rawNodes;
  rawNodes.reserve(committedNodes.size());
  for (auto& nodePtr : committedNodes)
  {
    rawNodes.push_back(static_cast<mdl::Node*>(nodePtr.release()));
  }

  auto nodesToAdd = kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>>{};
  nodesToAdd.insert({parent, std::move(rawNodes)});

  auto transaction = mdl::Transaction{map, "Sweep"};
  const auto addedNodes = mdl::addNodes(map, nodesToAdd);
  if (!addedNodes.empty())
  {
    m_selectedEdges.clear();
    m_selectedEdgeTracks.clear();
    m_sharedFace.reset();
    mdl::selectNodes(map, addedNodes);
    transaction.commit();
    selectionDidChangeNotifier();
    refreshViews();
    return true;
  }

  transaction.cancel();
  refreshViews();
  return false;
}

void SweepTool::cancelDrag()
{
  m_dragging = false;
  m_dragAcross = 0.0;
  m_dragLift = 0.0;
  m_dragRollNotches = 0;
  m_dragRollAngle = 0.0;
  m_dragSourceBrush = nullptr;
  m_dragFaceIndex.reset();
  m_dragGrabbedEdge.reset();
  m_lastResult.reset();
  m_dragSweepKind.reset();
  m_builderDroppedCount = 0u;
  m_lastErrorMessage.clear();
  m_restorePreviewAfterMaterialChange = false;
  clearPreview();
  refreshViews();
}

bool SweepTool::cancel()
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
  if (hasSelectedEdges())
  {
    clearSelection();
    return true;
  }
  return false;
}

bool SweepTool::hasPreview() const
{
  return !m_previewBrushes.empty();
}

size_t SweepTool::previewBrushCount() const
{
  return m_previewBrushes.size();
}

uint64_t SweepTool::previewBuildCount() const
{
  return m_previewBuildCount;
}

SweepTool::PreviewKey SweepTool::currentPreviewKey() const
{
  const double effectiveArcTurnAngle =
    (m_dragSweepKind && *m_dragSweepKind != mdl::EdgeSweepKind::Bend)
      ? std::min(m_arcTurnAngle, 90.0)
      : m_arcTurnAngle;
  return PreviewKey{
    m_dragAcross,
    m_dragLift,
    m_dragRollNotches,
    m_dragRollAngle,
    m_steps,
    effectiveArcTurnAngle,
    m_pitchAngle,
    m_snapToGrid,
    m_snapToGrid ? gridStep() : 0.0,
    m_dragFaceIndex,
  };
}

void SweepTool::updatePreview()
{
  clearPreview();
  m_lastResult.reset();
  m_builderDroppedCount = 0u;

  if (!m_dragging || !m_dragSourceBrush || !m_dragFaceIndex || !m_dragGrabbedEdge)
  {
    m_dragSweepKind.reset();
    return;
  }

  const auto input =
    buildSweepInput(m_dragSourceBrush, *m_dragFaceIndex, *m_dragGrabbedEdge);
  if (!input)
  {
    m_dragSweepKind.reset();
    return;
  }

  m_dragSweepKind = mdl::edgeSweepKind(*input);
  m_builtPreviewKey = currentPreviewKey();
  ++m_previewBuildCount;

  const auto params = mdl::EdgeSweepParams{
    m_dragAcross,
    m_dragLift,
    m_steps,
    m_dragRollNotches,
    m_snapToGrid ? gridStep() : 0.0,
    m_dragRollAngle,
    m_arcTurnAngle,
    m_pitchAngle,
  };

  auto sweepRes = mdl::sweepFaceEdges(*input, params);
  if (sweepRes.is_error())
  {
    const auto& msg = std::get<Error>(sweepRes.error()).msg;
    if (msg != m_lastErrorMessage)
    {
      m_lastErrorMessage = msg;
      m_document.logger().warn() << "Sweep failed: " << msg;
    }
    return;
  }

  m_lastErrorMessage.clear();
  m_lastResult = std::move(sweepRes.value());

  auto& map = m_document.map();
  const auto& sourceBrush = m_dragSourceBrush->brush();
  const auto& sourceFace = sourceBrush.face(*m_dragFaceIndex);
  const auto& sourceMaterialName = sourceFace.materialName();
  auto* sourceMaterial = map.materialManager().material(sourceMaterialName);

  std::vector<const mdl::BrushFace*> adjacentSideFaces;
  adjacentSideFaces.reserve(sourceBrush.faceCount());
  for (size_t fi = 0u; fi < sourceBrush.faceCount(); ++fi)
  {
    if (fi == *m_dragFaceIndex)
    {
      continue;
    }
    const auto& candidateFace = sourceBrush.face(fi);
    if (findSharedEdgeBetweenFaces(sourceFace, candidateFace).has_value())
    {
      adjacentSideFaces.push_back(&candidateFace);
    }
  }

  const auto builder =
    mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  m_previewBrushes.reserve(m_lastResult->brushes.size());
  for (const auto& pts : m_lastResult->brushes)
  {
    auto brushRes = builder.createBrush(pts, sourceMaterialName);
    if (brushRes.is_success())
    {
      auto brush = std::move(brushRes.value());
      for (auto& brushFace : brush.faces())
      {
        const mdl::BrushFace* matchedSide = nullptr;
        for (const auto* sideFace : adjacentSideFaces)
        {
          if (brushFace.coplanarWith(sideFace->boundary()))
          {
            matchedSide = sideFace;
            break;
          }
        }
        if (!matchedSide)
        {
          const vm::vec3d genNormal = vm::normalize(brushFace.normal());
          for (const auto* sideFace : adjacentSideFaces)
          {
            if (vm::dot(genNormal, vm::normalize(sideFace->normal())) >= 1.0 - 1e-4)
            {
              matchedSide = sideFace;
              break;
            }
          }
        }

        if (matchedSide)
        {
          if (const auto snap = matchedSide->takeUvCoordSystemSnapshot())
          {
            brushFace.restoreUvCoordSystemSnapshot(*snap);
            brushFace.copyAttributes(*matchedSide);
          }
          else
          {
            brushFace.setMaterialName(matchedSide->materialName());
            brushFace.setSurfaceAttributes(matchedSide->surfaceAttributes());
            if (brushFace.setUvAttributes(matchedSide->uvAttributes()).is_error())
            {
              brushFace.copyAttributes(*matchedSide);
            }
          }
          brushFace.setMaterial(
            map.materialManager().material(matchedSide->materialName()));
        }
        else
        {
          if (const auto snap = sourceFace.takeUvCoordSystemSnapshot())
          {
            if (
              std::abs(
                vm::dot(vm::normalize(brushFace.normal()), vm::normalize(sourceFace.normal())))
              >= 1.0 - 1e-4)
            {
              brushFace.restoreUvCoordSystemSnapshot(*snap);
              brushFace.copyAttributes(sourceFace);
            }
            else
            {
              brushFace.copyAttributes(sourceFace);
              brushFace.copyUvCoordSystemFromFace(
                *snap, sourceFace.uvAttributes(), sourceFace.boundary(), mdl::WrapStyle::Rotation);
            }
          }
          else
          {
            brushFace.setMaterialName(sourceMaterialName);
            brushFace.setSurfaceAttributes(sourceFace.surfaceAttributes());
            if (brushFace.setUvAttributes(sourceFace.uvAttributes()).is_error())
            {
              brushFace.copyAttributes(sourceFace);
            }
          }
          brushFace.setMaterial(sourceMaterial);
        }
      }
      auto node = std::make_unique<mdl::BrushNode>(std::move(brush));
      m_brushRenderer->addBrush(*node);
      m_previewBrushes.push_back(std::move(node));
    }
    else
    {
      ++m_builderDroppedCount;
    }
  }
}

void SweepTool::clearPreview()
{
  if (m_brushRenderer)
  {
    m_brushRenderer->clear();
  }
  m_previewBrushes.clear();
  m_builtPreviewKey.reset();
}

void SweepTool::render(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult) const
{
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

  auto renderService = render::RenderService{renderContext, renderBatch};

  if (!hasPreview())
  {
    renderService.setShowOccludedObjectsTransparent();
    renderService.setLineWidth(3.0f);
    renderService.setForegroundColor(pref(Preferences::HandleColor));
    for (const auto& entry : m_selectedEdges)
    {
      renderService.renderLine(
        vm::vec3f{entry.segment.start()}, vm::vec3f{entry.segment.end()});
      if (isEndOnIn2D(renderContext, entry.segment))
      {
        renderService.renderHandle(vm::vec3f{entry.segment.center()});
      }
    }

    using namespace mdl::HitFilters;
    if (!m_dragging && pickResult.first(type(BrushEdgeHitType)).isMatch())
    {
      const auto& hit = pickResult.first(type(BrushEdgeHitType));
      const auto& edgeData = hit.target<SweepBrushEdge>();
      renderService.setLineWidth(4.0f);
      renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
      renderService.renderLine(
        vm::vec3f{edgeData.segment.start()}, vm::vec3f{edgeData.segment.end()});
      if (isEndOnIn2D(renderContext, edgeData.segment))
      {
        renderService.renderHandleHighlight(vm::vec3f{edgeData.segment.center()});
      }
    }
  }
}

void SweepTool::recomputeSharedFace()
{
  m_sharedFace.reset();
  if (m_selectedEdges.empty())
  {
    return;
  }

  auto* brushNode = m_selectedEdges.front().brushNode;
  if (!brushNode)
  {
    return;
  }

  std::vector<vm::segment3d> segments;
  segments.reserve(m_selectedEdges.size());
  for (const auto& entry : m_selectedEdges)
  {
    if (entry.brushNode != brushNode)
    {
      return;
    }
    segments.push_back(entry.segment);
  }

  const auto commonFaces = findCommonFaceIndices(brushNode->brush(), segments);
  if (commonFaces.size() == 1u)
  {
    m_sharedFace = SweepSharedFace{brushNode, commonFaces.front()};
  }
}

void SweepTool::rebuildEdgeTracks()
{
  m_selectedEdgeTracks.clear();
  m_selectedEdgeTracks.reserve(m_selectedEdges.size());
  for (const auto& entry : m_selectedEdges)
  {
    if (!entry.brushNode)
    {
      m_selectedEdgeTracks.push_back(std::nullopt);
      continue;
    }
    const auto& brush = entry.brushNode->brush();
    const auto faces = findCommonFaceIndices(brush, {entry.segment});
    if (faces.size() >= 2u)
    {
      m_selectedEdgeTracks.push_back(EdgeTrack{faces[0], faces[1], brush.faceCount()});
    }
    else
    {
      m_selectedEdgeTracks.push_back(std::nullopt);
    }
  }
}

void SweepTool::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect(
    this, &SweepTool::documentWasLoaded);
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    this, &SweepTool::selectionDidChange);
  m_notifierConnection += m_document.nodesWillBeRemovedNotifier.connect(
    this, &SweepTool::nodesWillBeRemoved);
  m_notifierConnection += m_document.nodesDidChangeNotifier.connect(
    this, &SweepTool::nodesDidChange);
  m_notifierConnection += m_document.nodeLockingDidChangeNotifier.connect(
    this, &SweepTool::nodeLockingDidChange);
  m_notifierConnection += m_document.nodeVisibilityDidChangeNotifier.connect(
    this, &SweepTool::nodeVisibilityDidChange);
  m_notifierConnection += m_document.materialCollectionsWillChangeNotifier.connect(
    this, &SweepTool::materialCollectionsWillChange);
  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect(
    this, &SweepTool::materialCollectionsDidChange);
  m_notifierConnection +=
    m_document.gridDidChangeNotifier.connect(this, &SweepTool::gridDidChange);
  m_notifierConnection += m_document.editorContextDidChangeNotifier.connect(
    [this]() { handleNodeStateChange(); });
}

void SweepTool::documentWasLoaded()
{
  cancelDrag();
  clearSelection();
}

void SweepTool::selectionDidChange(const mdl::SelectionChange&)
{
  if (!m_dragging)
  {
    clearPreview();
    pruneInvalidSelections();
    refreshViews();
  }
}

void SweepTool::nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes)
{
  std::unordered_set<const mdl::Node*> removed{nodes.begin(), nodes.end()};
  const auto isRemoved = [&](const mdl::Node* node) {
    return !node || removed.contains(node) || node->isDescendantOf(nodes);
  };

  const size_t beforeCount = m_selectedEdges.size();
  std::erase_if(
    m_selectedEdges, [&](const auto& entry) { return isRemoved(entry.brushNode); });
  if (m_selectedEdges.size() != beforeCount)
  {
    recomputeSharedFace();
    rebuildEdgeTracks();
    selectionDidChangeNotifier();
  }

  if (m_dragging)
  {
    cancelDrag();
  }
  else
  {
    clearPreview();
  }
}

void SweepTool::nodesDidChange(const std::vector<mdl::Node*>& nodes)
{
  if (m_dragging)
  {
    cancelDrag();
  }
  else
  {
    clearPreview();
  }

  if (m_selectedEdges.empty())
  {
    return;
  }

  std::unordered_set<const mdl::Node*> changed{nodes.begin(), nodes.end()};
  const auto& selection = m_document.map().selection();
  std::unordered_set<const mdl::BrushNode*> selBrushes{
    selection.brushes.begin(), selection.brushes.end()};

  std::vector<SweepBrushEdge> updated;
  updated.reserve(m_selectedEdges.size());
  bool anyTouched = false;
  bool anyChanged = false;

  for (size_t i = 0u; i < m_selectedEdges.size(); ++i)
  {
    const auto& entry = m_selectedEdges[i];
    if (!entry.brushNode || !selBrushes.contains(entry.brushNode))
    {
      anyChanged = true;
      continue;
    }

    if (!changed.contains(entry.brushNode))
    {
      updated.push_back(entry);
      continue;
    }

    anyTouched = true;
    const auto& brush = entry.brushNode->brush();
    if (brush.hasEdge(entry.segment, 0.05))
    {
      updated.push_back(entry);
      continue;
    }

    if (
      i < m_selectedEdgeTracks.size() && m_selectedEdgeTracks[i]
      && brush.faceCount() == m_selectedEdgeTracks[i]->faceCount
      && m_selectedEdgeTracks[i]->faceA < brush.faceCount()
      && m_selectedEdgeTracks[i]->faceB < brush.faceCount())
    {
      if (
        const auto tracked = findSharedEdgeBetweenFaces(
          brush.face(m_selectedEdgeTracks[i]->faceA),
          brush.face(m_selectedEdgeTracks[i]->faceB)))
      {
        updated.push_back(SweepBrushEdge{entry.brushNode, *tracked});
        anyChanged = true;
        continue;
      }
    }

    anyChanged = true;
  }

  if (updated.size() >= 2u)
  {
    auto* brushNode = updated.front().brushNode;
    std::vector<vm::segment3d> segs;
    segs.reserve(updated.size());
    bool sameBrush = true;
    for (const auto& entry : updated)
    {
      if (entry.brushNode != brushNode)
      {
        sameBrush = false;
        break;
      }
      segs.push_back(entry.segment);
    }
    if (!sameBrush || findCommonFaceIndices(brushNode->brush(), segs).empty())
    {
      updated.clear();
      anyChanged = true;
    }
  }

  if (anyChanged)
  {
    m_selectedEdges = std::move(updated);
    recomputeSharedFace();
    rebuildEdgeTracks();
    selectionDidChangeNotifier();
    refreshViews();
  }
  else if (anyTouched)
  {
    rebuildEdgeTracks();
  }
}

void SweepTool::nodeLockingDidChange(const std::vector<mdl::Node*>&)
{
  handleNodeStateChange();
}

void SweepTool::nodeVisibilityDidChange(const std::vector<mdl::Node*>&)
{
  handleNodeStateChange();
}

void SweepTool::handleNodeStateChange()
{
  const auto& editorContext = m_document.map().editorContext();
  if (
    m_dragging && m_dragSourceBrush
    && (m_dragSourceBrush->locked() || !editorContext.visible(*m_dragSourceBrush)))
  {
    cancelDrag();
  }
  pruneInvalidSelections();
  refreshViews();
}

void SweepTool::materialCollectionsWillChange()
{
  m_restorePreviewAfterMaterialChange = m_dragging;
  clearPreview();
}

void SweepTool::materialCollectionsDidChange()
{
  const bool restorePreview =
    std::exchange(m_restorePreviewAfterMaterialChange, false);
  if (restorePreview && m_dragging)
  {
    updatePreview();
    refreshViews();
  }
}

void SweepTool::gridDidChange()
{
  if (m_dragging && m_snapToGrid)
  {
    updatePreview();
    refreshViews();
  }
}

void SweepTool::pruneInvalidSelections()
{
  const auto& map = m_document.map();
  const auto& selection = map.selection();
  const auto& editorContext = map.editorContext();
  std::unordered_set<const mdl::BrushNode*> selBrushes{
    selection.brushes.begin(), selection.brushes.end()};

  const size_t beforeCount = m_selectedEdges.size();
  std::erase_if(m_selectedEdges, [&](const auto& entry) {
    return !entry.brushNode || !selBrushes.contains(entry.brushNode)
           || entry.brushNode->locked() || !editorContext.visible(*entry.brushNode)
           || !entry.brushNode->brush().hasEdge(entry.segment, 0.05);
  });

  if (m_selectedEdges.size() != beforeCount)
  {
    recomputeSharedFace();
    rebuildEdgeTracks();
    selectionDidChangeNotifier();
  }
}

} // namespace tb::ui

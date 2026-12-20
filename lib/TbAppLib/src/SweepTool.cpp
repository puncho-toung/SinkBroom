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

std::string formatSingleResultStatus(const mdl::EdgeSweepResult& res)
{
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
  case mdl::EdgeSweepKind::Straight:
    text = fmt::format("Extrude {}", formatMetric(res.straight));
    if (res.radius > 1e-6)
    {
      text += fmt::format(" w {}", formatMetric(res.radius));
    }
    break;
  }

  return text;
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

void SweepTool::resetDragState()
{
  m_dragging = false;
  m_multiDrag = false;
  m_dragAcross = 0.0;
  m_dragLift = 0.0;
  m_dragRollNotches = 0;
  m_dragRollAngle = 0.0;
  m_dragSourceBrush = nullptr;
  m_dragFaceIndex.reset();
  m_dragGrabbedEdge.reset();
  m_dragTargets.clear();
  m_dragGroupMode.reset();
  m_lastResult.reset();
  m_lastResults.clear();
  m_dragSweepKind.reset();
  m_dragTargetKinds.clear();
  m_builderDroppedCount = 0u;
  m_lastErrorMessage.clear();
  m_restorePreviewAfterMaterialChange = false;
}

bool SweepTool::doActivate()
{
  connectObservers();
  resetDragState();
  clearPreview();
  pruneInvalidSelections();
  refreshViews();
  return true;
}

bool SweepTool::doDeactivate()
{
  m_notifierConnection.disconnect();
  resetDragState();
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

int SweepTool::elbowSegments() const
{
  return m_elbowSegments;
}

void SweepTool::setElbowSegments(const int segments)
{
  const int clamped = std::clamp(segments, MinElbowSegments, MaxElbowSegments);
  if (m_elbowSegments != clamped)
  {
    m_elbowSegments = clamped;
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
        m_builtPreviewKey && previewKeysEqual(*m_builtPreviewKey, nextKey);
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

bool SweepTool::multiDragging() const
{
  return m_dragging && m_multiDrag;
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

const std::vector<SweepBrushTarget>& SweepTool::dragTargets() const
{
  return m_dragTargets;
}

const std::optional<mdl::MultiSweepGroupMode>& SweepTool::dragGroupMode() const
{
  return m_dragGroupMode;
}

const std::optional<mdl::EdgeSweepResult>& SweepTool::lastResult() const
{
  return m_lastResult;
}

const std::vector<mdl::EdgeSweepResult>& SweepTool::lastResults() const
{
  return m_lastResults;
}

size_t SweepTool::totalDroppedCount() const
{
  size_t geomDropped = 0u;
  if (m_multiDrag)
  {
    for (const auto& res : m_lastResults)
    {
      geomDropped += res.dropped;
    }
  }
  else if (m_lastResult)
  {
    geomDropped = m_lastResult->dropped;
  }
  return geomDropped + m_builderDroppedCount;
}

std::string SweepTool::dragStatusText() const
{
  if (m_multiDrag)
  {
    if (m_lastResults.empty())
    {
      return {};
    }

    std::string text = fmt::format("{} brushes", m_dragTargets.size());
    if (m_dragGroupMode)
    {
      switch (*m_dragGroupMode)
      {
      case mdl::MultiSweepGroupMode::Identical:
        break;
      case mdl::MultiSweepGroupMode::Mirrored:
        text += " Mirrored";
        break;
      case mdl::MultiSweepGroupMode::Radial:
        text += " Radial";
        break;
      case mdl::MultiSweepGroupMode::Heterogenous:
        text += " Heterogenous";
        break;
      }
    }

    size_t bendCount = 0u;
    size_t foldCount = 0u;
    size_t domeCount = 0u;
    size_t straightCount = 0u;
    for (const auto& res : m_lastResults)
    {
      switch (res.kind)
      {
      case mdl::EdgeSweepKind::Bend:
        ++bendCount;
        break;
      case mdl::EdgeSweepKind::Fold:
        ++foldCount;
        break;
      case mdl::EdgeSweepKind::Dome:
        ++domeCount;
        break;
      case mdl::EdgeSweepKind::Straight:
        ++straightCount;
        break;
      }
    }

    const size_t distinctKinds =
      (bendCount > 0u ? 1u : 0u) + (foldCount > 0u ? 1u : 0u) + (domeCount > 0u ? 1u : 0u)
      + (straightCount > 0u ? 1u : 0u);

    if (distinctKinds == 1u)
    {
      const mdl::EdgeSweepResult* displayResult = &m_lastResults.front();
      for (const auto& res : m_lastResults)
      {
        if (!res.brushes.empty())
        {
          displayResult = &res;
          break;
        }
      }
      text += ": " + formatSingleResultStatus(*displayResult);
    }
    else
    {
      std::string parts;
      const auto appendPart = [&](const size_t count, const char* label) {
        if (count == 0u)
        {
          return;
        }
        if (!parts.empty())
        {
          parts += ", ";
        }
        parts += fmt::format("{} {}", count, label);
      };
      appendPart(bendCount, "Bend");
      appendPart(foldCount, "Fold");
      appendPart(domeCount, "Dome");
      appendPart(straightCount, "Extrude");
      if (!parts.empty())
      {
        text += ": " + parts;
      }
    }

    const size_t dropped = totalDroppedCount();
    if (dropped > 0u)
    {
      text += fmt::format(" ({} dropped)", dropped);
    }
    return text;
  }

  if (!m_lastResult)
  {
    return {};
  }

  std::string text = formatSingleResultStatus(*m_lastResult);
  const size_t dropped = totalDroppedCount();
  if (dropped > 0u)
  {
    text += fmt::format(" ({} dropped)", dropped);
  }
  return text;
}

std::string SweepTool::dragParamsText() const
{
  const std::string elbowText =
    m_elbowSegments <= 1 ? "Straight" : fmt::format("{}", m_elbowSegments);
  return fmt::format(
    "Arc: {} deg  Pitch: {} deg  Steps: {}  Elbow: {}{}",
    static_cast<int>(std::lround(m_arcTurnAngle)),
    static_cast<int>(std::lround(m_pitchAngle)),
    m_steps,
    elbowText,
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

std::vector<mdl::BrushNode*> SweepTool::selectedEdgeBrushes() const
{
  std::vector<mdl::BrushNode*> brushes;
  for (const auto& entry : m_selectedEdges)
  {
    if (
      entry.brushNode
      && std::ranges::find(brushes, entry.brushNode) == brushes.end())
    {
      brushes.push_back(entry.brushNode);
    }
  }
  return brushes;
}

size_t SweepTool::selectedBrushCount() const
{
  return selectedEdgeBrushes().size();
}

std::vector<SweepBrushEdge> SweepTool::selectedEdgesForBrush(
  const mdl::BrushNode* brushNode) const
{
  std::vector<SweepBrushEdge> result;
  if (!brushNode)
  {
    return result;
  }
  for (const auto& entry : m_selectedEdges)
  {
    if (entry.brushNode == brushNode)
    {
      result.push_back(entry);
    }
  }
  return result;
}

std::optional<size_t> SweepTool::sharedFaceForBrush(
  const mdl::BrushNode* brushNode) const
{
  if (!brushNode)
  {
    return std::nullopt;
  }
  std::vector<vm::segment3d> segments;
  for (const auto& entry : m_selectedEdges)
  {
    if (entry.brushNode == brushNode)
    {
      segments.push_back(entry.segment);
    }
  }
  if (segments.empty())
  {
    return std::nullopt;
  }
  const auto commonFaces = findCommonFaceIndices(brushNode->brush(), segments);
  if (commonFaces.size() == 1u)
  {
    return commonFaces.front();
  }
  return std::nullopt;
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
    else
    {
      std::vector<vm::segment3d> candidateSegmentsForBrush;
      for (const auto& entry : m_selectedEdges)
      {
        if (entry.brushNode == brushNode)
        {
          candidateSegmentsForBrush.push_back(entry.segment);
        }
      }

      if (candidateSegmentsForBrush.empty())
      {
        m_selectedEdges.push_back(SweepBrushEdge{brushNode, canon});
      }
      else
      {
        candidateSegmentsForBrush.push_back(canon);
        const auto commonFaces =
          findCommonFaceIndices(brushNode->brush(), candidateSegmentsForBrush);
        if (!commonFaces.empty())
        {
          m_selectedEdges.push_back(SweepBrushEdge{brushNode, canon});
        }
        else
        {
          // Ctrl+click on an incompatible edge replaces only this brush's selected edges.
          std::erase_if(
            m_selectedEdges,
            [&](const auto& entry) { return entry.brushNode == brushNode; });
          m_selectedEdges.push_back(SweepBrushEdge{brushNode, canon});
        }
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
      continue;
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
  resetDragState();
  m_dragging = true;
  m_multiDrag = false;
  m_dragSourceBrush = grabbedEdge.brushNode;
  m_dragFaceIndex = resolvedFaceIndex;
  m_dragGrabbedEdge = grabbedEdge;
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
  if (!m_dragging || m_multiDrag)
  {
    return;
  }
  m_dragAcross = std::max(0.0, across);
  m_dragLift = std::max(0.0, lift);
  m_dragRollNotches = rollNotches;
  m_dragRollAngle = rollAngle;

  const auto nextKey = currentPreviewKey();
  const bool unchanged =
    m_builtPreviewKey && previewKeysEqual(*m_builtPreviewKey, nextKey);

  if (!unchanged)
  {
    updatePreview();
  }
  refreshViews();
}

void SweepTool::beginMultiDrag(
  const SweepBrushEdge& grabbedEdge,
  std::vector<SweepBrushTarget> targets,
  const std::optional<mdl::MultiSweepGroupMode> mode)
{
  resetDragState();
  m_dragging = true;
  m_multiDrag = true;
  m_dragSourceBrush = grabbedEdge.brushNode;
  m_dragGrabbedEdge = grabbedEdge;
  m_dragTargets = std::move(targets);
  m_dragGroupMode = mode;
  clearPreview();
}

void SweepTool::setMultiDragTargets(
  std::vector<SweepBrushTarget> targets,
  const std::optional<mdl::MultiSweepGroupMode> mode)
{
  m_dragTargets = std::move(targets);
  m_dragGroupMode = mode;
  m_dragTargetKinds.clear();
  m_builtPreviewKey.reset();
}

void SweepTool::updateMultiDrag(
  const std::vector<SweepBrushTarget>& targets,
  const int rollNotches,
  const double rollAngle)
{
  if (!m_dragging || !m_multiDrag)
  {
    return;
  }

  m_dragTargets = targets;
  for (auto& target : m_dragTargets)
  {
    target.across = std::max(0.0, target.across);
    target.lift = std::max(0.0, target.lift);
  }
  if (!m_dragTargets.empty())
  {
    m_dragAcross = m_dragTargets.front().across;
    m_dragLift = m_dragTargets.front().lift;
  }
  else
  {
    m_dragAcross = 0.0;
    m_dragLift = 0.0;
  }
  m_dragRollNotches = rollNotches;
  m_dragRollAngle = rollAngle;

  const auto nextKey = currentPreviewKey();
  const bool unchanged =
    m_builtPreviewKey && previewKeysEqual(*m_builtPreviewKey, nextKey);

  if (!unchanged)
  {
    updatePreview();
  }
  refreshViews();
}

bool SweepTool::endDrag()
{
  auto* fallbackSourceBrush = m_dragSourceBrush;
  resetDragState();

  if (m_previewBrushes.empty())
  {
    clearPreview();
    pruneInvalidSelections();
    refreshViews();
    return false;
  }

  // Clear renderer before releasing preview nodes to avoid dangling brush pointers.
  m_brushRenderer->clear();
  auto committedEntries = std::move(m_previewBrushes);
  m_previewBrushes.clear();
  m_builtPreviewKey.reset();

  auto& map = m_document.map();
  auto nodesToAdd = kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>>{};
  for (auto& entry : committedEntries)
  {
    auto* sourceBrush = entry.sourceBrush ? entry.sourceBrush : fallbackSourceBrush;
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
    nodesToAdd[parent].push_back(static_cast<mdl::Node*>(entry.node.release()));
  }

  auto transaction = mdl::Transaction{map, "Sweep"};
  const auto addedNodes = mdl::addNodes(map, nodesToAdd);
  if (!addedNodes.empty())
  {
    mdl::selectNodes(map, addedNodes);
    if (!transaction.commit())
    {
      pruneInvalidSelections();
      refreshViews();
      return false;
    }
    m_selectedEdges.clear();
    m_selectedEdgeTracks.clear();
    m_sharedFace.reset();
    selectionDidChangeNotifier();
    refreshViews();
    return true;
  }

  transaction.cancel();
  pruneInvalidSelections();
  refreshViews();
  return false;
}

void SweepTool::cancelDrag()
{
  resetDragState();
  clearPreview();
  pruneInvalidSelections();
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
  double effectiveArcTurnAngle = m_arcTurnAngle;
  if (m_multiDrag)
  {
    if (!m_dragTargetKinds.empty())
    {
      const bool anyBend = std::ranges::any_of(
        m_dragTargetKinds, [](const auto k) { return k == mdl::EdgeSweepKind::Bend; });
      const bool anyFoldOrDome = std::ranges::any_of(m_dragTargetKinds, [](const auto k) {
        return k == mdl::EdgeSweepKind::Fold || k == mdl::EdgeSweepKind::Dome;
      });
      if (!anyBend)
      {
        effectiveArcTurnAngle = anyFoldOrDome ? std::min(m_arcTurnAngle, 90.0) : 90.0;
      }
    }
  }
  else if (m_dragSweepKind && *m_dragSweepKind != mdl::EdgeSweepKind::Bend)
  {
    effectiveArcTurnAngle = std::min(m_arcTurnAngle, 90.0);
  }

  std::vector<PreviewTargetKey> targetKeys;
  if (m_multiDrag)
  {
    targetKeys.reserve(m_dragTargets.size());
    for (const auto& target : m_dragTargets)
    {
      targetKeys.push_back(PreviewTargetKey{
        target.brushNode,
        target.faceIndex,
        target.grabbedEdge.segment,
        target.straightOnly,
        target.across,
        target.lift,
      });
    }
  }

  return PreviewKey{
    m_multiDrag,
    m_dragAcross,
    m_dragLift,
    m_dragRollNotches,
    m_dragRollAngle,
    m_steps,
    m_elbowSegments,
    effectiveArcTurnAngle,
    m_pitchAngle,
    m_snapToGrid,
    m_snapToGrid ? gridStep() : 0.0,
    m_dragFaceIndex,
    std::move(targetKeys),
  };
}

bool SweepTool::previewKeysEqual(const PreviewKey& lhs, const PreviewKey& rhs)
{
  if (
    lhs.multiDrag != rhs.multiDrag || std::abs(lhs.across - rhs.across) > 1e-9
    || std::abs(lhs.lift - rhs.lift) > 1e-9 || lhs.rollNotches != rhs.rollNotches
    || std::abs(lhs.rollAngle - rhs.rollAngle) > 1e-9 || lhs.steps != rhs.steps
    || lhs.elbowSegments != rhs.elbowSegments
    || std::abs(lhs.arcTurnAngle - rhs.arcTurnAngle) > 1e-9
    || std::abs(lhs.pitchAngle - rhs.pitchAngle) > 1e-9
    || lhs.snapToGrid != rhs.snapToGrid || std::abs(lhs.gridSize - rhs.gridSize) > 1e-9
    || lhs.faceIndex != rhs.faceIndex || lhs.targets.size() != rhs.targets.size())
  {
    return false;
  }

  for (size_t i = 0u; i < lhs.targets.size(); ++i)
  {
    const auto& a = lhs.targets[i];
    const auto& b = rhs.targets[i];
    if (
      a.brushNode != b.brushNode || a.faceIndex != b.faceIndex
      || !segmentsMatch(a.grabbedSegment, b.grabbedSegment)
      || a.straightOnly != b.straightOnly || std::abs(a.across - b.across) > 1e-9
      || std::abs(a.lift - b.lift) > 1e-9)
    {
      return false;
    }
  }
  return true;
}

void SweepTool::buildPreviewBrushesForTarget(
  mdl::BrushNode* sourceBrushNode,
  const size_t faceIndex,
  const mdl::EdgeSweepResult& sweepResult)
{
  if (!sourceBrushNode || faceIndex >= sourceBrushNode->brush().faceCount())
  {
    return;
  }

  auto& map = m_document.map();
  const auto& sourceBrush = sourceBrushNode->brush();
  const auto& sourceFace = sourceBrush.face(faceIndex);
  const auto& sourceMaterialName = sourceFace.materialName();
  auto* sourceMaterial = map.materialManager().material(sourceMaterialName);

  std::vector<const mdl::BrushFace*> adjacentSideFaces;
  adjacentSideFaces.reserve(sourceBrush.faceCount());
  for (size_t fi = 0u; fi < sourceBrush.faceCount(); ++fi)
  {
    if (fi == faceIndex)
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

  m_previewBrushes.reserve(m_previewBrushes.size() + sweepResult.brushes.size());
  for (const auto& pts : sweepResult.brushes)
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
      m_previewBrushes.push_back(PreviewBrushEntry{sourceBrushNode, std::move(node)});
    }
    else
    {
      ++m_builderDroppedCount;
    }
  }
}

void SweepTool::updatePreview()
{
  clearPreview();
  m_lastResult.reset();
  m_lastResults.clear();
  m_builderDroppedCount = 0u;

  if (!m_dragging)
  {
    m_dragSweepKind.reset();
    m_dragTargetKinds.clear();
    return;
  }

  if (m_multiDrag)
  {
    m_dragSweepKind.reset();
    m_dragTargetKinds.clear();
    if (m_dragTargets.empty())
    {
      return;
    }

    std::vector<std::optional<mdl::EdgeSweepInput>> inputs;
    inputs.reserve(m_dragTargets.size());
    m_dragTargetKinds.reserve(m_dragTargets.size());
    bool anyValidInput = false;
    for (const auto& target : m_dragTargets)
    {
      auto input = buildSweepInput(target.brushNode, target.faceIndex, target.grabbedEdge);
      if (input)
      {
        anyValidInput = true;
        m_dragTargetKinds.push_back(
          target.straightOnly ? mdl::EdgeSweepKind::Straight : mdl::edgeSweepKind(*input));
      }
      inputs.push_back(std::move(input));
    }

    if (!anyValidInput)
    {
      m_dragTargetKinds.clear();
      return;
    }

    m_builtPreviewKey = currentPreviewKey();
    ++m_previewBuildCount;

    bool anySuccess = false;
    for (size_t i = 0u; i < m_dragTargets.size(); ++i)
    {
      if (!inputs[i])
      {
        continue;
      }
      const auto& target = m_dragTargets[i];
      const auto params = mdl::EdgeSweepParams{
        target.across,
        target.lift,
        m_steps,
        m_dragRollNotches,
        m_snapToGrid ? gridStep() : 0.0,
        m_dragRollAngle,
        m_arcTurnAngle,
        m_pitchAngle,
        target.straightOnly,
        m_elbowSegments,
      };

      auto sweepRes = mdl::sweepFaceEdges(*inputs[i], params);
      if (sweepRes.is_error())
      {
        const auto& msg = std::get<Error>(sweepRes.error()).msg;
        if (msg != m_lastErrorMessage)
        {
          m_lastErrorMessage = msg;
          m_document.logger().warn() << "Sweep failed: " << msg;
        }
        continue;
      }

      anySuccess = true;
      auto resVal = std::move(sweepRes.value());
      buildPreviewBrushesForTarget(target.brushNode, target.faceIndex, resVal);
      if (!m_lastResult)
      {
        m_lastResult = resVal;
      }
      m_lastResults.push_back(std::move(resVal));
    }

    if (anySuccess)
    {
      m_lastErrorMessage.clear();
    }
    return;
  }

  if (!m_dragSourceBrush || !m_dragFaceIndex || !m_dragGrabbedEdge)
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
    false,
    m_elbowSegments,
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
  buildPreviewBrushesForTarget(m_dragSourceBrush, *m_dragFaceIndex, *m_lastResult);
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
  const auto brushes = selectedEdgeBrushes();
  if (brushes.size() != 1u)
  {
    return;
  }

  auto* brushNode = brushes.front();
  if (const auto faceIndex = sharedFaceForBrush(brushNode))
  {
    m_sharedFace = SweepSharedFace{brushNode, *faceIndex};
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
    // Cancel active drag without pruning yet so edge tracking below follows transforms.
    resetDragState();
    clearPreview();
    refreshViews();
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
    std::vector<mdl::BrushNode*> distinctBrushes;
    for (const auto& entry : updated)
    {
      if (
        entry.brushNode
        && std::ranges::find(distinctBrushes, entry.brushNode) == distinctBrushes.end())
      {
        distinctBrushes.push_back(entry.brushNode);
      }
    }

    std::unordered_set<const mdl::BrushNode*> invalidatedBrushes;
    for (auto* brushNode : distinctBrushes)
    {
      std::vector<vm::segment3d> segs;
      for (const auto& entry : updated)
      {
        if (entry.brushNode == brushNode)
        {
          segs.push_back(entry.segment);
        }
      }
      if (segs.size() >= 2u && findCommonFaceIndices(brushNode->brush(), segs).empty())
      {
        invalidatedBrushes.insert(brushNode);
      }
    }

    if (!invalidatedBrushes.empty())
    {
      std::erase_if(updated, [&](const auto& entry) {
        return invalidatedBrushes.contains(entry.brushNode);
      });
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
  const auto isInvalidDragBrush = [&](const mdl::BrushNode* brush) {
    return brush && (brush->locked() || !editorContext.visible(*brush));
  };

  if (m_dragging)
  {
    bool invalid = isInvalidDragBrush(m_dragSourceBrush);
    for (const auto& target : m_dragTargets)
    {
      invalid = invalid || isInvalidDragBrush(target.brushNode);
    }
    if (m_multiDrag && m_dragTargets.empty())
    {
      for (const auto& entry : m_selectedEdges)
      {
        invalid = invalid || isInvalidDragBrush(entry.brushNode);
      }
    }
    if (invalid)
    {
      cancelDrag();
    }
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

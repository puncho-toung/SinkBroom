/*
 Copyright (C) 2026 TrenchBroom contributors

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

#include "ui/CurveShapeToolController.h"

#include "base/Color.h"
#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "prefs/Preferences.h"
#include "render/RenderService.h"
#include "ui/CurveShapeTool.h"
#include "ui/GestureTracker.h"
#include "ui/HandleDragTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "vm/bbox.h"
#include "vm/distance.h"
#include "vm/intersection.h"
#include "vm/line.h"
#include "vm/plane.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace tb::ui
{
namespace
{

constexpr double EdgePickRadiusScale2D = 1.5;
constexpr double EdgePickRadiusScale3D = 2.0;
constexpr double MaxEmptySpaceClickDistance = 8192.0;

struct ResolvedPoint
{
  vm::vec3d point;
  vm::plane3d plane;
  std::optional<vm::vec3d> surfaceNormal;
  std::optional<vm::vec3d> seamNormal;
  bool onBrush = false;
};

struct Resolve3DResult
{
  std::optional<ResolvedPoint> resolved;
  bool tooFarEmptySpace = false;
};

bool isBrushTrackingActive(const CurveShapeTool& tool)
{
  return tool.document().map().selection().hasBrushes();
}

bool applyCurveMouseScroll(
  CurveShapeTool& tool,
  const InputState& inputState,
  ScrollNotchAccumulator& scrollAccumulator,
  const bool dragging)
{
  if (
    inputState.modifierKeysDown(ModifierKeys::CtrlCmd)
    || inputState.modifierKeysDown(ModifierKeys::Alt))
  {
    return false;
  }

  const bool shiftDown = inputState.modifierKeysDown(ModifierKeys::Shift);
  if (!dragging && !shiftDown && tool.points().empty())
  {
    return false;
  }

  if (!hasScrollInput(inputState))
  {
    return false;
  }

  const int notchDelta = scrollAccumulator.consume(inputState);
  if (notchDelta != 0)
  {
    if (shiftDown)
    {
      tool.cycleExtrudeOrientation(notchDelta);
    }
    else
    {
      const double step = std::max(1.0, tool.grid().actualSize());
      tool.setWidth(tool.parameters().width + static_cast<double>(notchDelta) * step);
    }
  }

  return true;
}

vm::plane3d workingPlane2D(const CurveShapeTool& tool, const gl::Camera& camera)
{
  if (const auto& lockedPlane = tool.plane())
  {
    return *lockedPlane;
  }

  // Flip camera direction so normal points toward the 2D camera (+Z in XY, -Y in XZ, +X in YZ)
  const auto normal = -vm::vec3d{vm::get_abs_max_component_axis(camera.direction())};
  const auto anchor = tool.document().map().referenceBounds().center();
  return vm::plane3d{tool.grid().snap(anchor), normal};
}

std::optional<ResolvedPoint> resolvePoint2D(
  const CurveShapeTool& tool, const InputState& inputState)
{
  const auto plane = workingPlane2D(tool, inputState.camera());
  if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane))
  {
    const auto hitPt = vm::point_at_distance(inputState.pickRay(), *t);
    const auto snapped = tool.grid().snap(hitPt, plane);
    return ResolvedPoint{snapped, plane, std::nullopt, std::nullopt, false};
  }
  return std::nullopt;
}

Resolve3DResult resolvePoint3DBrushTracking(
  const CurveShapeTool& tool,
  const InputState& inputState,
  const std::optional<vm::plane3d>& fallbackEmptyPlane = std::nullopt)
{
  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(type(mdl::BrushNode::BrushHitType));
  if (const auto faceHandle = mdl::hitToFaceHandle(hit))
  {
    const auto* brushNode = faceHandle->node();
    const auto& face = faceHandle->face();
    const auto facePlane = face.boundary();
    const auto faceNormal = vm::length(facePlane.normal) > 1e-6
                              ? vm::normalize(facePlane.normal)
                              : vm::vec3d{0.0, 0.0, 1.0};
    const auto& grid = tool.grid();
    const auto hitPt = hit.hitPoint();
    const auto snappedOnFace = grid.snap(hitPt, facePlane);
    const double worldTol = std::max(1.0, grid.actualSize() * 0.25);
    const double maxScreenWorldDist = std::max(worldTol * 3.0, grid.actualSize() * 1.25);
    const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));

    // 1. Check vertex snap first (bounded world distance or screen-space handle pick)
    const mdl::BrushVertex* bestVertex = nullptr;
    double bestVertexDist = std::numeric_limits<double>::max();
    for (const auto* vertex : face.vertices())
    {
      const auto pos = vertex->position();
      const double rawDist = vm::distance(pos, hitPt);
      const double snapDist = vm::distance(pos, snappedOnFace);
      const double minWorldDist = std::min(rawDist, snapDist);
      const bool screenHit = inputState.camera()
                               .pickPointHandle(inputState.pickRay(), pos, handleRadius)
                               .has_value();
      if (
        (minWorldDist < worldTol || (screenHit && rawDist < maxScreenWorldDist))
        && rawDist < bestVertexDist)
      {
        bestVertex = vertex;
        bestVertexDist = rawDist;
      }
    }

    if (bestVertex != nullptr)
    {
      auto normalSum = vm::vec3d::zero();
      for (const auto* incidentFace : brushNode->brush().incidentFaces(bestVertex))
      {
        if (vm::length(incidentFace->boundary().normal) > 1e-6)
        {
          normalSum = normalSum + vm::normalize(incidentFace->boundary().normal);
        }
      }
      const auto vertexNormal =
        vm::length(normalSum) > 1e-6 ? vm::normalize(normalSum) : faceNormal;
      const auto vertexPos = bestVertex->position();
      return Resolve3DResult{
        ResolvedPoint{vertexPos, facePlane, faceNormal, vertexNormal, true}, false};
    }

    // 2. Check edge snap
    const mdl::BrushEdge* bestEdge = nullptr;
    double bestEdgeDist = std::numeric_limits<double>::max();
    double bestEdgeProj = 0.0;
    for (const auto* edge : face.edges())
    {
      const auto seg = edge->segment();
      const auto distRes = vm::distance(seg, hitPt);
      const bool screenHit =
        inputState.camera()
          .pickLineSegmentHandle(inputState.pickRay(), seg, handleRadius)
          .has_value();
      if (
        (distRes.distance < worldTol
         || (screenHit && distRes.distance < maxScreenWorldDist))
        && distRes.distance < bestEdgeDist)
      {
        bestEdge = edge;
        bestEdgeDist = distRes.distance;
        bestEdgeProj = distRes.position;
      }
    }

    if (bestEdge != nullptr)
    {
      const auto seg = bestEdge->segment();
      const auto segVec = seg.end() - seg.start();
      const double segLen = vm::length(segVec);
      auto edgePt = hitPt;
      if (grid.snap())
      {
        if (const auto snappedEdge = grid.snap(hitPt, seg))
        {
          edgePt = *snappedEdge;
        }
        else
        {
          edgePt = segLen > 1e-6
                     ? (seg.start() + std::clamp(bestEdgeProj, 0.0, segLen) * (segVec / segLen))
                     : seg.start();
        }
      }
      else
      {
        edgePt = segLen > 1e-6
                   ? (seg.start() + std::clamp(bestEdgeProj, 0.0, segLen) * (segVec / segLen))
                   : seg.start();
      }

      if (segLen > 1e-6)
      {
        const auto segDir = segVec / segLen;
        const double tProj = std::clamp(vm::dot(edgePt - seg.start(), segDir), 0.0, segLen);
        if (tProj <= 1e-6)
        {
          edgePt = seg.start();
        }
        else if (tProj >= segLen - 1e-6)
        {
          edgePt = seg.end();
        }
        else
        {
          edgePt = seg.start() + tProj * segDir;
          for (size_t axis = 0u; axis < 3u; ++axis)
          {
            if (std::abs(seg.start()[axis] - seg.end()[axis]) <= 1e-6)
            {
              edgePt[axis] = seg.start()[axis];
            }
            else
            {
              const double rounded = std::round(edgePt[axis]);
              if (std::abs(edgePt[axis] - rounded) < 1e-9)
              {
                edgePt[axis] = rounded;
              }
            }
          }
        }
      }

      auto normalSum = vm::vec3d::zero();
      const auto addEdgeFaceNormal = [&](const mdl::BrushFaceGeometry* faceGeom) {
        if (faceGeom)
        {
          if (const auto faceIdx = faceGeom->payload())
          {
            const auto& fn = brushNode->brush().face(*faceIdx).boundary().normal;
            if (vm::length(fn) > 1e-6)
            {
              normalSum = normalSum + vm::normalize(fn);
            }
          }
        }
      };
      addEdgeFaceNormal(bestEdge->firstFace());
      if (bestEdge->fullySpecified())
      {
        addEdgeFaceNormal(bestEdge->secondFace());
      }
      const auto edgeNormal =
        vm::length(normalSum) > 1e-6 ? vm::normalize(normalSum) : faceNormal;
      return Resolve3DResult{
        ResolvedPoint{edgePt, facePlane, faceNormal, edgeNormal, true}, false};
    }

    // 3. Face interior
    return Resolve3DResult{
      ResolvedPoint{snappedOnFace, facePlane, faceNormal, std::nullopt, true}, false};
  }

  // Empty space fallback in brush-tracking mode (always uses a face plane, never a 45 deg seam)
  if (fallbackEmptyPlane && vm::length(fallbackEmptyPlane->normal) > 1e-6)
  {
    const auto fbNormal = vm::normalize(fallbackEmptyPlane->normal);
    const auto fbPlane = vm::plane3d{
      fallbackEmptyPlane->distance / vm::length(fallbackEmptyPlane->normal), fbNormal};
    if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), fbPlane))
    {
      if (*t > MaxEmptySpaceClickDistance)
      {
        return Resolve3DResult{std::nullopt, true};
      }
      const auto hitPt = vm::point_at_distance(inputState.pickRay(), *t);
      const auto snapped = tool.grid().snap(hitPt, fbPlane);
      return Resolve3DResult{
        ResolvedPoint{snapped, fbPlane, fbNormal, std::nullopt, false}, false};
    }
    return Resolve3DResult{std::nullopt, false};
  }

  if (!tool.points().empty())
  {
    const auto lastNormal = tool.pointNormalAt(tool.points().size() - 1u);
    const auto lastPlane = vm::plane3d{tool.points().back(), lastNormal};
    if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), lastPlane))
    {
      if (*t > MaxEmptySpaceClickDistance)
      {
        return Resolve3DResult{std::nullopt, true};
      }
      const auto hitPt = vm::point_at_distance(inputState.pickRay(), *t);
      const auto snapped = tool.grid().snap(hitPt, lastPlane);
      return Resolve3DResult{
        ResolvedPoint{snapped, lastPlane, lastNormal, std::nullopt, false}, false};
    }
    return Resolve3DResult{std::nullopt, false};
  }

  const auto& map = tool.document().map();
  const auto anchor = map.selectionBounds() ? map.selectionBounds()->center()
                                            : map.referenceBounds().center();
  const auto plane = vm::horizontal_plane(tool.grid().snap(anchor));
  if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane))
  {
    const auto hitPt = vm::point_at_distance(inputState.pickRay(), *t);
    const auto cameraPos = vm::vec3d{inputState.camera().position()};
    if (vm::distance(cameraPos, hitPt) > MaxEmptySpaceClickDistance)
    {
      return Resolve3DResult{std::nullopt, true};
    }
    const auto snapped = tool.grid().snap(hitPt, plane);
    return Resolve3DResult{
      ResolvedPoint{snapped, plane, plane.normal, std::nullopt, false}, false};
  }
  return Resolve3DResult{std::nullopt, true};
}

Resolve3DResult resolvePoint3D(const CurveShapeTool& tool, const InputState& inputState)
{
  if (isBrushTrackingActive(tool))
  {
    return resolvePoint3DBrushTracking(tool, inputState);
  }

  if (const auto& lockedPlane = tool.plane())
  {
    if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), *lockedPlane))
    {
      const auto hitPt = vm::point_at_distance(inputState.pickRay(), *t);
      const auto snapped = tool.grid().snap(hitPt, *lockedPlane);
      return Resolve3DResult{
        ResolvedPoint{snapped, *lockedPlane, std::nullopt, std::nullopt, false}, false};
    }
    return Resolve3DResult{std::nullopt, false};
  }

  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(type(mdl::BrushNode::BrushHitType));
  if (const auto faceHandle = mdl::hitToFaceHandle(hit))
  {
    const auto plane = faceHandle->face().boundary();
    const auto snapped = tool.grid().snap(hit.hitPoint(), plane);
    return Resolve3DResult{
      ResolvedPoint{snapped, plane, std::nullopt, std::nullopt, false}, false};
  }

  // Fallback horizontal plane when clicking empty space in 3D
  const auto& map = tool.document().map();
  const auto anchor = map.selectionBounds() ? map.selectionBounds()->center()
                                            : map.referenceBounds().center();
  const auto plane = vm::horizontal_plane(tool.grid().snap(anchor));
  if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane))
  {
    const auto hitPt = vm::point_at_distance(inputState.pickRay(), *t);
    const auto cameraPos = vm::vec3d{inputState.camera().position()};
    if (vm::distance(cameraPos, hitPt) > MaxEmptySpaceClickDistance)
    {
      return Resolve3DResult{std::nullopt, true};
    }
    const auto snapped = tool.grid().snap(hitPt, plane);
    return Resolve3DResult{
      ResolvedPoint{snapped, plane, std::nullopt, std::nullopt, false}, false};
  }
  return Resolve3DResult{std::nullopt, true};
}

Resolve3DResult resolvePoint3DForMove(
  const CurveShapeTool& tool,
  const InputState& inputState,
  const size_t movingIndex,
  const CurveShapeTool::StateSnapshot& initialSnapshot)
{
  if (isBrushTrackingActive(tool))
  {
    std::optional<vm::plane3d> fallbackPlane;
    const auto planeForIndex = [&](const size_t idx) -> std::optional<vm::plane3d> {
      if (idx < initialSnapshot.points.size() && idx < initialSnapshot.pointNormals.size())
      {
        const auto& n = initialSnapshot.pointNormals[idx];
        if (vm::length(n) > 1e-6)
        {
          return vm::plane3d{initialSnapshot.points[idx], vm::normalize(n)};
        }
      }
      return std::nullopt;
    };

    fallbackPlane = planeForIndex(movingIndex);
    if (!fallbackPlane && movingIndex > 0u)
    {
      fallbackPlane = planeForIndex(movingIndex - 1u);
    }
    if (!fallbackPlane && movingIndex + 1u < initialSnapshot.points.size())
    {
      fallbackPlane = planeForIndex(movingIndex + 1u);
    }
    if (!fallbackPlane)
    {
      fallbackPlane = initialSnapshot.plane;
    }

    return resolvePoint3DBrushTracking(tool, inputState, fallbackPlane);
  }

  const auto lockedPlane = tool.plane() ? tool.plane() : initialSnapshot.plane;
  if (lockedPlane)
  {
    if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), *lockedPlane))
    {
      if (*t > MaxEmptySpaceClickDistance)
      {
        return Resolve3DResult{std::nullopt, true};
      }
      const auto hitPt = vm::point_at_distance(inputState.pickRay(), *t);
      const auto snapped = tool.grid().snap(hitPt, *lockedPlane);
      return Resolve3DResult{
        ResolvedPoint{snapped, *lockedPlane, std::nullopt, std::nullopt, false}, false};
    }
  }
  return Resolve3DResult{std::nullopt, false};
}

std::optional<size_t> pickCurveVertex(
  const CurveShapeTool& tool, const InputState& inputState)
{
  const auto& pts = tool.points();
  if (pts.empty())
  {
    return std::nullopt;
  }

  const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));
  const double pickRadius = handleRadius * 1.5;

  double bestDist = std::numeric_limits<double>::max();
  std::optional<size_t> bestIdx;
  for (size_t i = 0u; i < pts.size(); ++i)
  {
    if (
      const auto dist = inputState.camera().pickPointHandle(
        inputState.pickRay(), pts[i], pickRadius))
    {
      if (*dist < bestDist)
      {
        bestDist = *dist;
        bestIdx = i;
      }
    }
  }
  return bestIdx;
}

bool isClosingHit(
  const CurveShapeTool& tool, const InputState& inputState, const vm::vec3d& snapped)
{
  if (tool.closed() || tool.points().size() < 3u)
  {
    return false;
  }

  const auto& p0 = tool.points().front();
  if (vm::squared_distance(snapped, p0) < 1e-12)
  {
    return true;
  }

  const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));
  return inputState.camera()
    .pickPointHandle(inputState.pickRay(), p0, handleRadius * 1.5)
    .has_value();
}

std::optional<vm::vec3d> pickCurveEdge(
  const CurveShapeTool& tool, const InputState& inputState, const double radiusScale)
{
  const auto& pts = tool.points();
  if (pts.size() < 2u)
  {
    return std::nullopt;
  }

  const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));
  const double pickRadius = handleRadius * radiusScale;
  const size_t segCount = tool.closed() ? pts.size() : (pts.size() - 1u);

  double bestDist = std::numeric_limits<double>::max();
  std::optional<vm::vec3d> bestHit;

  const auto testSegments = [&](const bool extruded) {
    for (size_t i = 0u; i < segCount; ++i)
    {
      const size_t nextIdx = (i + 1u) % pts.size();
      auto a = pts[i];
      auto b = pts[nextIdx];
      if (extruded)
      {
        const auto orient = tool.parameters().extrudeOrientation;
        const auto nA =
          tool.isCoplanar() ? tool.bandGeometry().frame.normal : tool.pointNormalAt(i);
        const auto nB = tool.isCoplanar() ? tool.bandGeometry().frame.normal
                                          : tool.pointNormalAt(nextIdx);
        a = a + tool.extrudeHeight() * curveExtrudeDirection(orient, nA);
        b = b + tool.extrudeHeight() * curveExtrudeDirection(orient, nB);
      }
      if (
        const auto dist = inputState.camera().pickLineSegmentHandle(
          inputState.pickRay(), vm::segment3d{a, b}, pickRadius))
      {
        if (*dist < bestDist)
        {
          bestDist = *dist;
          bestHit = vm::point_at_distance(inputState.pickRay(), *dist);
        }
      }
    }
  };

  testSegments(false);
  if (tool.isExtruded() && tool.plane().has_value())
  {
    testSegments(true);
  }

  return bestHit;
}

bool computeShiftHoverBand(
  const CurveShapeTool& tool, const InputState& inputState, const double radiusScale)
{
  return inputState.modifierKeysDown(ModifierKeys::Shift) && tool.points().size() >= 2u
         && (tool.pickFlatBand(inputState.pickRay()).has_value()
             || pickCurveEdge(tool, inputState, radiusScale).has_value());
}

class CurveExtrudeTracker : public GestureTracker
{
private:
  CurveShapeTool& m_tool;
  vm::vec3d m_anchor;
  double m_initialHeight;
  double m_lastHeight;
  double m_baseHeight;
  float m_startMouseY = 0.0f;
  double m_rayStartProj = 0.0;
  bool m_hasRayStartProj = false;
  CurveExtrudeOrientation m_lastOrientation;
  ScrollNotchAccumulator m_scrollAccumulator;

  std::optional<double> projectRayToAxis(
    const InputState& inputState, const vm::vec3d& dir) const
  {
    const auto dist = vm::distance(inputState.pickRay(), vm::line3d{m_anchor, dir});
    if (dist.parallel)
    {
      return std::nullopt;
    }
    return dist.position2;
  }

  void reanchor(const InputState& inputState)
  {
    const auto dir = m_tool.activeExtrudeDirection(m_anchor);
    m_lastOrientation = m_tool.parameters().extrudeOrientation;
    m_baseHeight = m_tool.extrudeHeight();
    m_startMouseY = inputState.mouseY();
    m_hasRayStartProj = false;
    const double viewDot =
      std::abs(vm::dot(dir, vm::vec3d{inputState.camera().direction()}));
    if (viewDot < 0.95)
    {
      if (const auto proj = projectRayToAxis(inputState, dir))
      {
        m_rayStartProj = *proj;
        m_hasRayStartProj = true;
      }
    }
  }

public:
  CurveExtrudeTracker(
    CurveShapeTool& tool, const InputState& initialInputState, const vm::vec3d& anchor)
    : m_tool{tool}
    , m_anchor{anchor}
    , m_initialHeight{tool.extrudeHeight()}
    , m_lastHeight{tool.extrudeHeight()}
    , m_baseHeight{tool.extrudeHeight()}
    , m_lastOrientation{tool.parameters().extrudeOrientation}
  {
    reanchor(initialInputState);
  }

  void mouseScroll(const InputState& inputState) override
  {
    const auto prevOrientation = m_tool.parameters().extrudeOrientation;
    applyCurveMouseScroll(m_tool, inputState, m_scrollAccumulator, true);
    if (m_tool.parameters().extrudeOrientation != prevOrientation)
    {
      reanchor(inputState);
    }
  }

  bool update(const InputState& inputState) override
  {
    if (m_tool.parameters().extrudeOrientation != m_lastOrientation)
    {
      reanchor(inputState);
    }

    const auto dir = m_tool.activeExtrudeDirection(m_anchor);
    const double viewDot =
      std::abs(vm::dot(dir, vm::vec3d{inputState.camera().direction()}));

    double delta = 0.0;
    if (viewDot < 0.95)
    {
      const auto proj = projectRayToAxis(inputState, dir);
      if (!proj)
      {
        return true;
      }
      if (!m_hasRayStartProj)
      {
        m_rayStartProj = *proj;
        m_hasRayStartProj = true;
      }
      delta = *proj - m_rayStartProj;
    }
    else
    {
      const double worldPerPixel = static_cast<double>(
        inputState.camera().perspectiveScalingFactor(vm::vec3f{m_anchor}));
      delta = static_cast<double>(m_startMouseY - inputState.mouseY()) * worldPerPixel;
    }

    const auto& grid = m_tool.grid();
    const double rawHeight = m_baseHeight + delta;
    const double nextHeight = grid.snap() ? grid.snap(rawHeight) : rawHeight;
    if (std::abs(nextHeight - m_lastHeight) > 1e-6)
    {
      m_lastHeight = nextHeight;
      m_tool.setExtrudeHeightPreview(nextHeight);
    }
    return true;
  }

  void end(const InputState&) override
  {
    m_tool.commitExtrudeHeight(m_initialHeight, m_tool.extrudeHeight());
  }

  void cancel() override { m_tool.setExtrudeHeightPreview(m_initialHeight); }

  bool needsPickResult() const override { return false; }

  std::optional<vm::vec3d> activeDragPoint() const override
  {
    return m_anchor + m_tool.activeExtrudeDirection(m_anchor) * m_lastHeight;
  }
};

class CurveMovePointTracker : public GestureTracker
{
private:
  CurveShapeTool& m_tool;
  size_t m_pointIndex;
  bool m_is3D;
  CurveShapeTool::StateSnapshot m_initialSnapshot;
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  CurveMovePointTracker(CurveShapeTool& tool, const size_t pointIndex, const bool is3D)
    : m_tool{tool}
    , m_pointIndex{pointIndex}
    , m_is3D{is3D}
    , m_initialSnapshot{tool.captureSnapshot()}
  {
  }

  void mouseScroll(const InputState& inputState) override
  {
    applyCurveMouseScroll(m_tool, inputState, m_scrollAccumulator, true);
  }

  bool update(const InputState& inputState) override
  {
    if (m_pointIndex >= m_tool.points().size() || m_tool.isExtruded())
    {
      return false;
    }

    if (m_is3D)
    {
      if (
        const auto res =
          resolvePoint3DForMove(m_tool, inputState, m_pointIndex, m_initialSnapshot);
        res.resolved)
      {
        m_tool.movePointPreview(
          m_pointIndex,
          res.resolved->point,
          res.resolved->plane,
          res.resolved->surfaceNormal,
          res.resolved->seamNormal);
      }
    }
    else
    {
      if (const auto resolved = resolvePoint2D(m_tool, inputState))
      {
        m_tool.movePointPreview(m_pointIndex, resolved->point, resolved->plane);
      }
    }

    return true;
  }

  void end(const InputState&) override
  {
    if (
      m_pointIndex >= m_tool.points().size()
      || m_pointIndex >= m_initialSnapshot.points.size())
    {
      return;
    }

    m_tool.commitSnapshotChange(std::move(m_initialSnapshot), "Move Curve Point");
  }

  void cancel() override { m_tool.restoreSnapshot(m_initialSnapshot); }

  bool needsPickResult() const override { return m_is3D; }

  std::optional<vm::vec3d> activeDragPoint() const override
  {
    if (m_pointIndex < m_tool.points().size())
    {
      return m_tool.points()[m_pointIndex];
    }
    return std::nullopt;
  }
};

bool cancelCurveTool(CurveShapeTool& tool, const bool isActive)
{
  if (!isActive)
  {
    return false;
  }

  if (!tool.points().empty() || tool.isExtruded() || tool.hasBrushes())
  {
    tool.clearCurve();
    return true;
  }
  return false;
}

void renderCurveTool(
  CurveShapeTool& tool,
  const InputState& inputState,
  const std::optional<vm::vec3d>& hoverPoint,
  const std::optional<vm::vec3d>& hoverNormal,
  const std::optional<size_t>& hoveredPointIndex,
  const bool hoverOnBrush,
  const bool hoveringStartPoint,
  const bool shiftHoverBand,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  tool.render(renderContext, renderBatch);

  auto renderService = render::RenderService{renderContext, renderBatch};

  const auto& points = tool.points();
  const auto& band = tool.bandGeometry();
  const double extrudeHeight = tool.extrudeHeight();
  const bool isExtruded = tool.isExtruded();
  const bool brushTracking = isBrushTrackingActive(tool);
  const bool shiftHover =
    shiftHoverBand && inputState.modifierKeysDown(ModifierKeys::Shift)
    && points.size() >= 2u;

  // Draw the flat band polygons around the line before (and subtly during) extrusion
  if (!band.polygons3D.empty())
  {
    const float fillAlpha =
      isExtruded ? (shiftHover ? 0.35f : 0.10f) : (shiftHover ? 0.45f : 0.22f);
    const auto fillColor = RgbaF{pref(Preferences::HandleColor).to<RgbF>(), fillAlpha};
    const auto outlineColor = pref(Preferences::SelectedEdgeColor);

    for (const auto& poly3D : band.polygons3D)
    {
      if (poly3D.size() < 3u)
      {
        continue;
      }

      auto pos3f = std::vector<vm::vec3f>{};
      pos3f.reserve(poly3D.size());
      for (const auto& p : poly3D)
      {
        pos3f.push_back(vm::vec3f{p});
      }

      renderService.setForegroundColor(fillColor);
      renderService.renderFilledPolygon(pos3f);
      std::reverse(pos3f.begin(), pos3f.end());
      renderService.renderFilledPolygon(pos3f);

      renderService.setForegroundColor(outlineColor);
      renderService.setLineWidth(1.5f);
      renderService.renderPolygonOutline(pos3f);
    }
  }

  // Draw live brush-tracking hover marker + surface-normal tick
  if (brushTracking && !tool.closed() && hoverPoint)
  {
    const auto markerColor = hoverOnBrush ? pref(Preferences::SelectedHandleColor)
                                          : pref(Preferences::HandleColor);
    renderService.setForegroundColor(markerColor);
    renderService.renderHandle(vm::vec3f{*hoverPoint});

    if (hoverNormal && vm::length(*hoverNormal) > 1e-6)
    {
      const double tickLen = std::max(8.0, tool.grid().actualSize() * 0.75);
      const auto tip = *hoverPoint + tickLen * vm::normalize(*hoverNormal);
      renderService.setLineWidth(2.0f);
      renderService.renderLine(vm::vec3f{*hoverPoint}, vm::vec3f{tip});
    }
  }

  // Draw centerline and vertex handles
  if (!points.empty())
  {
    auto strip = std::vector<vm::vec3f>{};
    strip.reserve(points.size() + (tool.closed() ? 1u : 0u));
    for (const auto& p : points)
    {
      strip.push_back(vm::vec3f{p});
    }
    if (tool.closed() && points.size() >= 3u)
    {
      strip.push_back(vm::vec3f{points.front()});
    }

    renderService.setForegroundColor(pref(Preferences::HandleColor));
    renderService.setLineWidth(2.0f);
    if (strip.size() >= 2u)
    {
      renderService.renderLineStrip(strip);
    }

    if (!tool.closed() && hoverPoint)
    {
      renderService.setForegroundColor(
        RgbaF{pref(Preferences::HandleColor).to<RgbF>(), 0.65f});
      renderService.setLineWidth(1.0f);
      renderService.renderLine(vm::vec3f{points.back()}, vm::vec3f{*hoverPoint});
    }

    renderService.setForegroundColor(pref(Preferences::HandleColor));
    for (size_t i = 0u; i < points.size(); ++i)
    {
      const bool highlightStart =
        (i == 0u && hoveringStartPoint && !tool.closed() && points.size() >= 3u);
      const bool highlightHovered =
        (!isExtruded && hoveredPointIndex && *hoveredPointIndex == i);
      if (highlightStart || highlightHovered)
      {
        renderService.renderHandleHighlight(vm::vec3f{points[i]});
      }
      else
      {
        renderService.renderHandle(vm::vec3f{points[i]});
      }
    }
  }

  // Heads-up text
  const auto& params = tool.parameters();
  const auto styleText =
    params.cornerStyle == CurveCornerStyle::Square
      ? std::string{"Square"}
      : fmt::format("Rounded ({}/90 deg)", params.facesPer90);
  const auto* extrudeText = curveExtrudeOrientationName(params.extrudeOrientation);
  const auto trackTag = brushTracking ? " [Brush-Track]" : "";
  const size_t pieceCount = band.polygons3D.size();

  std::string headsUp;
  if (points.size() < 2u)
  {
    if (points.empty() && tool.farClickHint())
    {
      headsUp = fmt::format(
        "Curve Shape{}: click nearer or on a brush (W {:.1f}, {}, Extrude: {})",
        trackTag,
        params.width,
        styleText,
        extrudeText);
    }
    else
    {
      headsUp = fmt::format(
        "Curve Shape{} (W {:.1f}, {}, Extrude: {}) | Click to place points, "
        "Shift+Wheel: Axis",
        trackTag,
        params.width,
        styleText,
        extrudeText);
    }
  }
  else if (!isExtruded)
  {
    if (tool.needsExtrudeHint())
    {
      headsUp = fmt::format(
        "Curve Shape{}: Shift+Drag to extrude height before Enter ({} pieces, W {:.1f}, "
        "Extrude: {})",
        trackTag,
        pieceCount,
        params.width,
        extrudeText);
    }
    else
    {
      headsUp = fmt::format(
        "Curve Shape{} ({} pts, {} pieces, W {:.1f}, {}, Extrude: {}) | Drag pt: Move, "
        "Shift+Drag: Extrude, Wheel: Width, Shift+Wheel: Axis",
        trackTag,
        points.size(),
        pieceCount,
        params.width,
        styleText,
        extrudeText);
    }
  }
  else
  {
    const size_t skipped = tool.skippedBrushCount();
    if (skipped > 0u)
    {
      headsUp = fmt::format(
        "Curve Shape{} (H {:.1f}, W {:.1f}, Extrude: {}, {} brushes, {} invalid piece{} "
        "skipped) | Enter: Create, Shift+Drag: Height, Wheel: Width, Shift+Wheel: Axis",
        trackTag,
        extrudeHeight,
        params.width,
        extrudeText,
        tool.builtBrushCount(),
        skipped,
        skipped == 1u ? "" : "s");
    }
    else
    {
      headsUp = fmt::format(
        "Curve Shape{} (H {:.1f}, W {:.1f}, Extrude: {}, {} brushes) | Enter: Create, "
        "Shift+Drag: Height, Wheel: Width, Shift+Wheel: Axis",
        trackTag,
        extrudeHeight,
        params.width,
        extrudeText,
        tool.builtBrushCount());
    }
  }

  renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
  renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
  renderService.renderHeadsUp(headsUp);
}

} // namespace

CurveShapeToolController2D::CurveShapeToolController2D(CurveShapeTool& tool)
  : m_tool{tool}
{
  m_notifierConnection +=
    m_tool.toolActivatedNotifier.connect([this](Tool&) { resetHoverState(); });
  m_notifierConnection +=
    m_tool.toolDeactivatedNotifier.connect([this](Tool&) { resetHoverState(); });
  m_notifierConnection +=
    m_tool.undoStateDidChangeNotifier.connect([this]() { syncHoverStateFromTool(); });
}

Tool& CurveShapeToolController2D::tool()
{
  return m_tool;
}

const Tool& CurveShapeToolController2D::tool() const
{
  return m_tool;
}

const std::optional<vm::vec3d>& CurveShapeToolController2D::hoverPoint() const
{
  return m_hoverPoint;
}

const std::optional<size_t>& CurveShapeToolController2D::hoveredPointIndex() const
{
  return m_hoveredPointIndex;
}

bool CurveShapeToolController2D::hoveringStartPoint() const
{
  return m_hoveringStartPoint;
}

bool CurveShapeToolController2D::shiftHoverBand() const
{
  return m_shiftHoverBand;
}

void CurveShapeToolController2D::modifierKeyChange(const InputState& inputState)
{
  const bool nextShiftHover =
    computeShiftHoverBand(m_tool, inputState, EdgePickRadiusScale2D);
  const auto nextHoveredIdx =
    (!m_tool.isExtruded() && !inputState.modifierKeysDown(ModifierKeys::Shift))
      ? pickCurveVertex(m_tool, inputState)
      : std::nullopt;
  if (nextShiftHover != m_shiftHoverBand || nextHoveredIdx != m_hoveredPointIndex)
  {
    m_shiftHoverBand = nextShiftHover;
    m_hoveredPointIndex = nextHoveredIdx;
    refreshViews();
  }
}

void CurveShapeToolController2D::mouseMove(const InputState& inputState)
{
  std::optional<vm::vec3d> nextHover;
  bool nextHoverStart = false;
  if (!m_tool.closed() && !m_tool.isExtruded())
  {
    if (const auto resolved = resolvePoint2D(m_tool, inputState))
    {
      nextHover = resolved->point;
      nextHoverStart = isClosingHit(m_tool, inputState, resolved->point);
    }
  }

  const auto nextHoveredIdx =
    (!m_tool.isExtruded() && !inputState.modifierKeysDown(ModifierKeys::Shift))
      ? pickCurveVertex(m_tool, inputState)
      : std::nullopt;
  const bool nextShiftHover =
    computeShiftHoverBand(m_tool, inputState, EdgePickRadiusScale2D);

  if (
    nextHover != m_hoverPoint || nextHoveredIdx != m_hoveredPointIndex
    || nextHoverStart != m_hoveringStartPoint || nextShiftHover != m_shiftHoverBand)
  {
    m_hoverPoint = nextHover;
    m_hoveredPointIndex = nextHoveredIdx;
    m_hoveringStartPoint = nextHoverStart;
    m_shiftHoverBand = nextShiftHover;
    refreshViews();
  }
}

bool CurveShapeToolController2D::consumeMouseScroll(const InputState& inputState)
{
  return handleMouseScroll(inputState);
}

bool CurveShapeToolController2D::handleMouseScroll(const InputState& inputState)
{
  if (!toolActive())
  {
    return false;
  }
  return applyCurveMouseScroll(m_tool, inputState, m_scrollAccumulator, false);
}

bool CurveShapeToolController2D::mouseClick(const InputState& inputState)
{
  if (
    !inputState.mouseButtonsPressed(MouseButtons::Left)
    || !inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No))
  {
    return false;
  }

  if (m_tool.closed() || m_tool.isExtruded())
  {
    return false;
  }

  if (const auto resolved = resolvePoint2D(m_tool, inputState))
  {
    if (isClosingHit(m_tool, inputState, resolved->point))
    {
      return m_tool.closeCurve();
    }
    if (!m_tool.isExtruded() && pickCurveVertex(m_tool, inputState).has_value())
    {
      return true;
    }
    return m_tool.addPoint(resolved->point, resolved->plane);
  }
  return false;
}

std::unique_ptr<GestureTracker> CurveShapeToolController2D::acceptMouseDrag(
  const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  if (inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    if (m_tool.points().size() < 2u || !m_tool.plane().has_value())
    {
      return nullptr;
    }

    auto hitPt = m_tool.pickFlatBand(inputState.pickRay());
    if (!hitPt)
    {
      hitPt = pickCurveEdge(m_tool, inputState, EdgePickRadiusScale2D);
    }
    if (!hitPt)
    {
      return nullptr;
    }

    return std::make_unique<CurveExtrudeTracker>(m_tool, inputState, *hitPt);
  }

  if (
    inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No)
    && !m_tool.isExtruded())
  {
    if (const auto idx = pickCurveVertex(m_tool, inputState))
    {
      return std::make_unique<CurveMovePointTracker>(m_tool, *idx, false);
    }
  }

  return nullptr;
}

void CurveShapeToolController2D::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  renderCurveTool(
    m_tool,
    inputState,
    m_hoverPoint,
    std::nullopt,
    m_hoveredPointIndex,
    false,
    m_hoveringStartPoint,
    m_shiftHoverBand,
    renderContext,
    renderBatch);
}

bool CurveShapeToolController2D::cancel()
{
  if (cancelCurveTool(m_tool, toolActive()))
  {
    resetHoverState();
    return true;
  }
  return false;
}

void CurveShapeToolController2D::resetHoverState()
{
  m_hoverPoint.reset();
  m_hoveredPointIndex.reset();
  m_hoveringStartPoint = false;
  m_shiftHoverBand = false;
  m_scrollAccumulator.reset();
}

void CurveShapeToolController2D::syncHoverStateFromTool()
{
  if (m_tool.points().empty())
  {
    resetHoverState();
    return;
  }
  m_hoveredPointIndex.reset();
  if (m_tool.closed())
  {
    m_hoverPoint.reset();
    m_hoveringStartPoint = false;
  }
  else if (m_tool.points().size() < 3u)
  {
    m_hoveringStartPoint = false;
  }
  if (m_tool.points().size() < 2u)
  {
    m_shiftHoverBand = false;
  }
}

CurveShapeToolController3D::CurveShapeToolController3D(CurveShapeTool& tool)
  : m_tool{tool}
{
  m_notifierConnection +=
    m_tool.toolActivatedNotifier.connect([this](Tool&) { resetHoverState(); });
  m_notifierConnection +=
    m_tool.toolDeactivatedNotifier.connect([this](Tool&) { resetHoverState(); });
  m_notifierConnection +=
    m_tool.undoStateDidChangeNotifier.connect([this]() { syncHoverStateFromTool(); });
}

Tool& CurveShapeToolController3D::tool()
{
  return m_tool;
}

const Tool& CurveShapeToolController3D::tool() const
{
  return m_tool;
}

const std::optional<vm::vec3d>& CurveShapeToolController3D::hoverPoint() const
{
  return m_hoverPoint;
}

const std::optional<vm::vec3d>& CurveShapeToolController3D::hoverNormal() const
{
  return m_hoverNormal;
}

const std::optional<size_t>& CurveShapeToolController3D::hoveredPointIndex() const
{
  return m_hoveredPointIndex;
}

bool CurveShapeToolController3D::hoverOnBrush() const
{
  return m_hoverOnBrush;
}

bool CurveShapeToolController3D::hoveringStartPoint() const
{
  return m_hoveringStartPoint;
}

bool CurveShapeToolController3D::shiftHoverBand() const
{
  return m_shiftHoverBand;
}

void CurveShapeToolController3D::modifierKeyChange(const InputState& inputState)
{
  const bool nextShiftHover =
    computeShiftHoverBand(m_tool, inputState, EdgePickRadiusScale3D);
  const auto nextHoveredIdx =
    (!m_tool.isExtruded() && !inputState.modifierKeysDown(ModifierKeys::Shift))
      ? pickCurveVertex(m_tool, inputState)
      : std::nullopt;
  if (nextShiftHover != m_shiftHoverBand || nextHoveredIdx != m_hoveredPointIndex)
  {
    m_shiftHoverBand = nextShiftHover;
    m_hoveredPointIndex = nextHoveredIdx;
    refreshViews();
  }
}

void CurveShapeToolController3D::mouseMove(const InputState& inputState)
{
  std::optional<vm::vec3d> nextHover;
  std::optional<vm::vec3d> nextHoverNormal;
  bool nextHoverOnBrush = false;
  bool nextHoverStart = false;
  if (!m_tool.closed() && !m_tool.isExtruded())
  {
    if (const auto res = resolvePoint3D(m_tool, inputState); res.resolved)
    {
      nextHover = res.resolved->point;
      nextHoverNormal = res.resolved->surfaceNormal;
      nextHoverOnBrush = res.resolved->onBrush;
      nextHoverStart = isClosingHit(m_tool, inputState, res.resolved->point);
    }
  }

  const auto nextHoveredIdx =
    (!m_tool.isExtruded() && !inputState.modifierKeysDown(ModifierKeys::Shift))
      ? pickCurveVertex(m_tool, inputState)
      : std::nullopt;
  const bool nextShiftHover =
    computeShiftHoverBand(m_tool, inputState, EdgePickRadiusScale3D);

  if (
    nextHover != m_hoverPoint || nextHoverNormal != m_hoverNormal
    || nextHoveredIdx != m_hoveredPointIndex || nextHoverOnBrush != m_hoverOnBrush
    || nextHoverStart != m_hoveringStartPoint || nextShiftHover != m_shiftHoverBand)
  {
    m_hoverPoint = nextHover;
    m_hoverNormal = nextHoverNormal;
    m_hoveredPointIndex = nextHoveredIdx;
    m_hoverOnBrush = nextHoverOnBrush;
    m_hoveringStartPoint = nextHoverStart;
    m_shiftHoverBand = nextShiftHover;
    refreshViews();
  }
}

bool CurveShapeToolController3D::consumeMouseScroll(const InputState& inputState)
{
  return handleMouseScroll(inputState);
}

bool CurveShapeToolController3D::handleMouseScroll(const InputState& inputState)
{
  if (!toolActive())
  {
    return false;
  }
  return applyCurveMouseScroll(m_tool, inputState, m_scrollAccumulator, false);
}

bool CurveShapeToolController3D::mouseClick(const InputState& inputState)
{
  if (
    !inputState.mouseButtonsPressed(MouseButtons::Left)
    || !inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No))
  {
    return false;
  }

  if (m_tool.closed() || m_tool.isExtruded())
  {
    return false;
  }

  const auto res = resolvePoint3D(m_tool, inputState);
  if (res.resolved)
  {
    m_tool.setFarClickHint(false);
    if (isClosingHit(m_tool, inputState, res.resolved->point))
    {
      return m_tool.closeCurve();
    }
    if (!m_tool.isExtruded() && pickCurveVertex(m_tool, inputState).has_value())
    {
      return true;
    }
    return m_tool.addPoint(
      res.resolved->point,
      res.resolved->plane,
      res.resolved->surfaceNormal,
      res.resolved->seamNormal);
  }
  if (res.tooFarEmptySpace)
  {
    m_tool.setFarClickHint(true);
  }
  return false;
}

std::unique_ptr<GestureTracker> CurveShapeToolController3D::acceptMouseDrag(
  const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  if (inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    if (m_tool.points().size() < 2u || !m_tool.plane().has_value())
    {
      return nullptr;
    }

    auto hitPt = m_tool.pickFlatBand(inputState.pickRay());
    if (!hitPt)
    {
      hitPt = pickCurveEdge(m_tool, inputState, EdgePickRadiusScale3D);
    }
    if (!hitPt)
    {
      return nullptr;
    }

    return std::make_unique<CurveExtrudeTracker>(m_tool, inputState, *hitPt);
  }

  if (
    inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No)
    && !m_tool.isExtruded())
  {
    if (const auto idx = pickCurveVertex(m_tool, inputState))
    {
      return std::make_unique<CurveMovePointTracker>(m_tool, *idx, true);
    }
  }

  return nullptr;
}

void CurveShapeToolController3D::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  renderCurveTool(
    m_tool,
    inputState,
    m_hoverPoint,
    m_hoverNormal,
    m_hoveredPointIndex,
    m_hoverOnBrush,
    m_hoveringStartPoint,
    m_shiftHoverBand,
    renderContext,
    renderBatch);
}

bool CurveShapeToolController3D::cancel()
{
  if (cancelCurveTool(m_tool, toolActive()))
  {
    resetHoverState();
    return true;
  }
  return false;
}

void CurveShapeToolController3D::resetHoverState()
{
  m_hoverPoint.reset();
  m_hoverNormal.reset();
  m_hoveredPointIndex.reset();
  m_hoverOnBrush = false;
  m_hoveringStartPoint = false;
  m_shiftHoverBand = false;
  m_scrollAccumulator.reset();
}

void CurveShapeToolController3D::syncHoverStateFromTool()
{
  if (m_tool.points().empty())
  {
    resetHoverState();
    return;
  }
  m_hoveredPointIndex.reset();
  if (m_tool.closed())
  {
    m_hoverPoint.reset();
    m_hoverNormal.reset();
    m_hoverOnBrush = false;
    m_hoveringStartPoint = false;
  }
  else if (m_tool.points().size() < 3u)
  {
    m_hoveringStartPoint = false;
  }
  if (m_tool.points().size() < 2u)
  {
    m_shiftHoverBand = false;
  }
}

} // namespace tb::ui

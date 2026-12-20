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

#include "ui/BendTool.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GeometryDeformOps.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/Node.h"
#include "mdl/NodeContents.h"
#include "mdl/PatchGeometryOps.h"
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
#include "ui/Lasso.h"
#include "ui/MapDocument.h"

#include "kd/flat_map.h"
#include "kd/invoke.h"
#include "kd/result.h"
#include "kd/set_temp.h"

#include "vm/intersection.h"
#include "vm/polygon.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace tb::ui
{

const mdl::HitType::Type BendTool::FaceHandleHitType = mdl::HitType::freeType();
const mdl::HitType::Type BendTool::VertexHandleHitType = mdl::HitType::freeType();

namespace
{

constexpr double kVertexMatchEps = 1e-3;

bool samePoint(const vm::vec3d& a, const vm::vec3d& b)
{
  return vm::squared_distance(a, b) <= kVertexMatchEps * kVertexMatchEps;
}

vm::vec3d resolveVertexSpineNormal(
  const vm::vec3d& center, const vm::vec3d& delta, const vm::bbox3d& bounds)
{
  const vm::vec3d moveDir = vm::normalize(delta);
  const vm::vec3d rel = center - bounds.center();
  const vm::vec3d relPerp = rel - vm::dot(rel, moveDir) * moveDir;
  if (vm::squared_length(relPerp) > 1e-4)
  {
    const size_t axis = vm::find_abs_max_component(relPerp);
    return vm::vec3d::axis(axis) * (relPerp[axis] >= 0.0 ? 1.0 : -1.0);
  }

  // Fallback: pick longest bounding-box axis orthogonal to moveDir
  const vm::vec3d sz = bounds.size();
  size_t bestAxis = 0u;
  double bestScore = -1.0;
  for (size_t i = 0u; i < 3u; ++i)
  {
    const vm::vec3d ax = vm::vec3d::axis(i);
    const double ortho = 1.0 - std::abs(vm::dot(ax, moveDir));
    const double score = sz[i] * ortho;
    if (score > bestScore)
    {
      bestScore = score;
      bestAxis = i;
    }
  }
  return vm::vec3d::axis(bestAxis);
}

struct BendAxisMetrics
{
  vm::vec3d spineAxis;
  vm::vec3d anchor;
  double spanLength = 1.0;
  double maxCrossRadius = 0.0;
};

std::optional<BendAxisMetrics> computeAxisMetricsFromGeometry(
  const std::vector<const mdl::Brush*>& brushes,
  const std::vector<const mdl::BezierPatch*>& patches,
  const vm::vec3d& center,
  const vm::vec3d& normal,
  const double minSpan)
{
  if (vm::squared_length(normal) < 1e-8)
  {
    return std::nullopt;
  }

  vm::vec3d spineAxis = vm::normalize(normal);
  double minProj = std::numeric_limits<double>::max();
  double maxProj = -std::numeric_limits<double>::max();

  for (const auto* brush : brushes)
  {
    for (const auto* v : brush->vertices())
    {
      const double p = vm::dot(v->position(), spineAxis);
      minProj = std::min(minProj, p);
      maxProj = std::max(maxProj, p);
    }
  }
  for (const auto* patch : patches)
  {
    for (const auto& cp : patch->controlPoints())
    {
      const double p = vm::dot(cp.xyz(), spineAxis);
      minProj = std::min(minProj, p);
      maxProj = std::max(maxProj, p);
    }
  }

  if (minProj >= maxProj - 1e-6)
  {
    return std::nullopt;
  }

  const double centerProj = vm::dot(center, spineAxis);
  if (std::abs(centerProj - minProj) < std::abs(maxProj - centerProj))
  {
    spineAxis = -spineAxis;
    const double oldMin = minProj;
    minProj = -maxProj;
    maxProj = -oldMin;
  }

  double maxCrossRadius = 0.0;
  for (const auto* brush : brushes)
  {
    for (const auto* v : brush->vertices())
    {
      const vm::vec3d r = v->position() - center;
      const vm::vec3d lat = r - vm::dot(r, spineAxis) * spineAxis;
      maxCrossRadius = std::max(maxCrossRadius, vm::length(lat));
    }
  }
  for (const auto* patch : patches)
  {
    for (const auto& cp : patch->controlPoints())
    {
      const vm::vec3d r = cp.xyz() - center;
      const vm::vec3d lat = r - vm::dot(r, spineAxis) * spineAxis;
      maxCrossRadius = std::max(maxCrossRadius, vm::length(lat));
    }
  }

  const double spanLength = std::max(maxProj - minProj, minSpan);
  const double curProj = vm::dot(center, spineAxis);
  const vm::vec3d anchor = center + (minProj - curProj) * spineAxis;
  return BendAxisMetrics{spineAxis, anchor, spanLength, maxCrossRadius};
}

std::optional<mdl::BendSpec> computeBendSpecFromOffset(
  const BendAxisMetrics& metrics, const vm::vec3d& lateralOffset)
{
  const vm::vec3d bendVec =
    lateralOffset - vm::dot(lateralOffset, metrics.spineAxis) * metrics.spineAxis;
  const double bendDist = vm::length(bendVec);
  if (bendDist <= 1e-4)
  {
    return std::nullopt;
  }

  const vm::vec3d bendDir = bendVec / bendDist;
  const vm::vec3d hingeRaw = vm::cross(metrics.spineAxis, bendDir);
  if (vm::squared_length(hingeRaw) < 1e-8)
  {
    return std::nullopt;
  }

  const vm::vec3d hingeAxis = vm::normalize(hingeRaw);
  const double safeMaxAngle =
    metrics.maxCrossRadius > 1e-3
      ? std::clamp(
          0.45 * metrics.spanLength / metrics.maxCrossRadius,
          vm::Cd::pi() * 0.25,
          vm::Cd::pi())
      : vm::Cd::pi();
  const double totalAngle =
    std::clamp(bendDist / std::max(metrics.spanLength, 1.0), 0.0, safeMaxAngle);

  return mdl::BendSpec{
    metrics.anchor,
    metrics.spineAxis,
    bendDir,
    hingeAxis,
    metrics.spanLength,
    totalAngle};
}

} // namespace

BendTool::BendTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
  , m_brushRenderer{std::make_unique<render::BrushRenderer>()}
  , m_patchRenderer{std::make_unique<render::PatchRenderer>(document.map().editorContext())}
{
}

BendTool::~BendTool()
{
  clearPreview();
}

bool BendTool::doActivate()
{
  connectObservers();
  m_dragging = false;
  m_pendingVertexDrag = false;
  m_selectedFaceHandle.reset();
  m_selectedVertices.clear();
  m_keyboardSession.reset();
  m_activeSpec = std::nullopt;
  clearPreview();
  refreshViews();
  return true;
}

bool BendTool::doDeactivate()
{
  m_notifierConnection.disconnect();
  m_dragging = false;
  m_pendingVertexDrag = false;
  m_selectedFaceHandle.reset();
  m_selectedVertices.clear();
  m_keyboardSession.reset();
  m_activeSpec = std::nullopt;
  clearPreview();
  refreshViews();
  return true;
}

const mdl::Grid& BendTool::grid() const
{
  return m_document.map().grid();
}

bool BendTool::applies() const
{
  return m_document.map().selection().hasOnlyGeometryNodes();
}

bool BendTool::dragging() const
{
  return m_dragging;
}

bool BendTool::hasPreview() const
{
  return !m_previewBrushes.empty() || !m_previewPatches.empty();
}

int BendTool::slices() const
{
  return m_slices;
}

void BendTool::setSlices(const int slices)
{
  const int clamped = std::clamp(slices, MinSlices, MaxSlices);
  if (m_slices != clamped)
  {
    m_slices = clamped;
    if (m_dragging)
    {
      updatePreview();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool BendTool::snapToGrid() const
{
  return m_snapToGrid;
}

void BendTool::setSnapToGrid(const bool snapToGrid)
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

const std::optional<mdl::BendSpec>& BendTool::activeSpec() const
{
  return m_activeSpec;
}

std::optional<mdl::Hit> BendTool::pickFaceHandle(
  const vm::ray3d& pickRay, const gl::Camera& camera, const double handleRadius) const
{
  const auto& map = m_document.map();
  const auto& selection = map.selection();

  std::optional<mdl::Hit> bestHit;
  double bestRayDist = std::numeric_limits<double>::max();

  // First try explicit face center point handles
  for (auto* brushNode : selection.brushes)
  {
    if (!brushNode || brushNode->locked() || !map.editorContext().visible(*brushNode))
    {
      continue;
    }

    for (const auto& face : brushNode->brush().faces())
    {
      const vm::vec3d center = face.boundsCenter();
      if (const auto rayDist = camera.pickPointHandle(pickRay, center, handleRadius * 1.5))
      {
        if (*rayDist < bestRayDist)
        {
          bestRayDist = *rayDist;
          BendHandleData data;
          data.center = center;
          data.normal = vm::normalize(face.boundary().normal);
          data.vertices = face.vertexPositions();
          data.brushNode = brushNode;
          bestHit = mdl::Hit{
            FaceHandleHitType,
            *rayDist,
            vm::point_at_distance(pickRay, *rayDist),
            std::move(data)};
        }
      }
    }
  }

  for (auto* patchNode : selection.patches)
  {
    if (!patchNode || patchNode->locked() || !map.editorContext().visible(*patchNode))
    {
      continue;
    }

    for (const auto& edgeInfo : mdl::openPatchOuterEdges(*patchNode))
    {
      if (edgeInfo.polyline.empty())
      {
        continue;
      }
      const vm::vec3d mid = edgeInfo.polyline[edgeInfo.polyline.size() / 2u];
      if (const auto rayDist = camera.pickPointHandle(pickRay, mid, handleRadius * 1.5))
      {
        if (*rayDist < bestRayDist)
        {
          bestRayDist = *rayDist;
          BendHandleData data;
          data.center = mid;
          data.normal = vm::normalize(edgeInfo.avgOutwardTangent);
          data.vertices = edgeInfo.polyline;
          data.patchNode = patchNode;
          bestHit = mdl::Hit{
            FaceHandleHitType,
            *rayDist,
            vm::point_at_distance(pickRay, *rayDist),
            std::move(data)};
        }
      }
    }
  }

  if (bestHit)
  {
    return bestHit;
  }

  // Fallback: pick directly anywhere on a selected brush face or patch surface
  for (auto* brushNode : selection.brushes)
  {
    if (!brushNode || brushNode->locked() || !map.editorContext().visible(*brushNode))
    {
      continue;
    }

    for (const auto& face : brushNode->brush().faces())
    {
      if (const auto rayDist = face.intersectWithRay(pickRay))
      {
        if (*rayDist < bestRayDist)
        {
          bestRayDist = *rayDist;
          BendHandleData data;
          data.center = face.boundsCenter();
          data.normal = vm::normalize(face.boundary().normal);
          data.vertices = face.vertexPositions();
          data.brushNode = brushNode;
          bestHit = mdl::Hit{
            FaceHandleHitType,
            *rayDist,
            vm::point_at_distance(pickRay, *rayDist),
            std::move(data)};
        }
      }
    }
  }

  for (auto* patchNode : selection.patches)
  {
    if (!patchNode || patchNode->locked() || !map.editorContext().visible(*patchNode))
    {
      continue;
    }

    if (const auto patchHit = mdl::pickPatchSurfaceClosest(*patchNode, pickRay))
    {
      if (patchHit->distance < bestRayDist)
      {
        bestRayDist = patchHit->distance;
        BendHandleData data;
        data.center = patchNode->logicalBounds().center();
        data.normal = patchHit->normal;
        for (const auto& cp : patchNode->patch().controlPoints())
        {
          data.vertices.push_back(cp.xyz());
        }
        data.patchNode = patchNode;
        bestHit = mdl::Hit{
          FaceHandleHitType,
          patchHit->distance,
          patchHit->hitPoint,
          std::move(data)};
      }
    }
  }

  return bestHit;
}

void BendTool::pickHandles(
  const vm::ray3d& pickRay,
  const gl::Camera& camera,
  const double handleRadius,
  mdl::PickResult& pickResult) const
{
  const auto& map = m_document.map();
  const auto& selection = map.selection();

  std::optional<mdl::Hit> bestVertexHit;
  double bestVertexDist = std::numeric_limits<double>::max();

  auto checkVertex = [&](const vm::vec3d& pos) {
    if (const auto rayDist = camera.pickPointHandle(pickRay, pos, handleRadius * 1.5))
    {
      if (*rayDist < bestVertexDist)
      {
        bestVertexDist = *rayDist;
        bestVertexHit = mdl::Hit{
          VertexHandleHitType, *rayDist, vm::point_at_distance(pickRay, *rayDist), pos};
      }
    }
  };

  for (const auto* brushNode : selection.brushes)
  {
    if (!brushNode || brushNode->locked() || !map.editorContext().visible(*brushNode))
    {
      continue;
    }
    for (const auto* v : brushNode->brush().vertices())
    {
      checkVertex(v->position());
    }
  }
  for (const auto* patchNode : selection.patches)
  {
    if (!patchNode || patchNode->locked() || !map.editorContext().visible(*patchNode))
    {
      continue;
    }
    for (const auto& cp : patchNode->patch().controlPoints())
    {
      checkVertex(cp.xyz());
    }
  }

  if (bestVertexHit)
  {
    pickResult.addHit(*bestVertexHit);
  }
  if (const auto faceHit = pickFaceHandle(pickRay, camera, handleRadius))
  {
    pickResult.addHit(*faceHit);
  }
}

bool BendTool::hasSelectedHandle() const
{
  return m_selectedFaceHandle.has_value() || !m_selectedVertices.empty();
}

const std::vector<vm::vec3d>& BendTool::selectedVertices() const
{
  return m_selectedVertices;
}

const std::optional<BendHandleData>& BendTool::selectedFaceHandle() const
{
  return m_selectedFaceHandle;
}

void BendTool::selectFaceHandle(const BendHandleData& data)
{
  m_selectedVertices.clear();
  m_selectedFaceHandle = data;
  m_keyboardSession.reset();
  refreshViews();
}

void BendTool::selectVertexHandle(const vm::vec3d& position, const bool additive)
{
  m_selectedFaceHandle.reset();
  m_keyboardSession.reset();
  if (additive)
  {
    const auto it = std::ranges::find_if(
      m_selectedVertices, [&](const auto& p) { return samePoint(p, position); });
    if (it != m_selectedVertices.end())
    {
      m_selectedVertices.erase(it);
    }
    else
    {
      m_selectedVertices.push_back(position);
    }
  }
  else
  {
    m_selectedVertices = {position};
  }
  refreshViews();
}

void BendTool::selectVerticesInLasso(const Lasso& lasso, const bool additive)
{
  const auto& map = m_document.map();
  const auto& selection = map.selection();

  std::vector<vm::vec3d> allPositions;
  struct QuantizedPointKey
  {
    int64_t x, y, z;
    bool operator==(const QuantizedPointKey&) const = default;
  };
  struct QuantizedPointHash
  {
    size_t operator()(const QuantizedPointKey& k) const noexcept
    {
      size_t h = std::hash<int64_t>{}(k.x);
      h ^= std::hash<int64_t>{}(k.y) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
      h ^= std::hash<int64_t>{}(k.z) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
      return h;
    }
  };
  std::unordered_set<QuantizedPointKey, QuantizedPointHash> seenKeys;
  auto pushUnique = [&](const vm::vec3d& pos) {
    const auto key = QuantizedPointKey{
      static_cast<int64_t>(std::llround(pos.x() * 100.0)),
      static_cast<int64_t>(std::llround(pos.y() * 100.0)),
      static_cast<int64_t>(std::llround(pos.z() * 100.0)),
    };
    if (seenKeys.insert(key).second)
    {
      allPositions.push_back(pos);
    }
  };

  for (const auto* brushNode : selection.brushes)
  {
    if (!brushNode || brushNode->locked() || !map.editorContext().visible(*brushNode))
    {
      continue;
    }
    for (const auto* v : brushNode->brush().vertices())
    {
      pushUnique(v->position());
    }
  }
  for (const auto* patchNode : selection.patches)
  {
    if (!patchNode || patchNode->locked() || !map.editorContext().visible(*patchNode))
    {
      continue;
    }
    for (const auto& cp : patchNode->patch().controlPoints())
    {
      pushUnique(cp.xyz());
    }
  }

  std::vector<vm::vec3d> lassoed;
  lasso.selected(allPositions, std::back_inserter(lassoed));

  m_selectedFaceHandle.reset();
  m_keyboardSession.reset();
  if (!additive)
  {
    m_selectedVertices = std::move(lassoed);
  }
  else
  {
    for (const auto& pos : lassoed)
    {
      const auto it = std::ranges::find_if(
        m_selectedVertices, [&](const auto& p) { return samePoint(p, pos); });
      if (it != m_selectedVertices.end())
      {
        m_selectedVertices.erase(it);
      }
      else
      {
        m_selectedVertices.push_back(pos);
      }
    }
  }
  refreshViews();
}

void BendTool::deselectAllHandles()
{
  m_selectedFaceHandle.reset();
  m_selectedVertices.clear();
  m_keyboardSession.reset();
  refreshViews();
}

bool BendTool::moveSelectedHandle(const vm::vec3d& delta)
{
  if (m_dragging || !hasSelectedHandle() || !applies() || vm::is_zero(delta, 1e-6))
  {
    return false;
  }

  auto& map = m_document.map();
  const auto& selection = map.selection();

  if (!m_keyboardSession)
  {
    KeyboardBendSession session;
    std::optional<vm::bbox3d> bounds;
    const auto addBounds = [&](const vm::bbox3d& b) {
      bounds = bounds ? vm::merge(*bounds, b) : b;
    };
    for (auto* brushNode : selection.brushes)
    {
      if (!brushNode || brushNode->locked())
      {
        continue;
      }
      session.origBrushes.push_back({brushNode->parent(), brushNode->brush()});
      session.currentNodes.push_back(brushNode);
      addBounds(brushNode->logicalBounds());
    }
    for (auto* patchNode : selection.patches)
    {
      if (!patchNode || patchNode->locked())
      {
        continue;
      }
      session.origPatches.push_back({patchNode->parent(), patchNode->patch()});
      session.currentNodes.push_back(patchNode);
      addBounds(patchNode->logicalBounds());
    }
    if (session.currentNodes.empty() || !bounds)
    {
      return false;
    }

    if (m_selectedFaceHandle)
    {
      session.isFaceHandle = true;
      session.origCenter = m_selectedFaceHandle->center;
      session.origNormal = m_selectedFaceHandle->normal;
    }
    else
    {
      session.isFaceHandle = false;
      vm::vec3d sum{0, 0, 0};
      for (const auto& v : m_selectedVertices)
      {
        sum = sum + v;
      }
      session.origCenter = sum / static_cast<double>(m_selectedVertices.size());
      session.origSelectedVertices = m_selectedVertices;
      session.origNormal = resolveVertexSpineNormal(session.origCenter, delta, *bounds);
    }
    m_keyboardSession = std::move(session);
  }

  auto& session = *m_keyboardSession;

  // Build pointers to original snapshot geometry for axis metrics
  std::vector<const mdl::Brush*> origBrushPtrs;
  origBrushPtrs.reserve(session.origBrushes.size());
  std::optional<vm::bbox3d> origBounds;
  const auto addOrigBounds = [&](const vm::bbox3d& b) {
    origBounds = origBounds ? vm::merge(*origBounds, b) : b;
  };
  for (const auto& ob : session.origBrushes)
  {
    origBrushPtrs.push_back(&ob.brush);
    addOrigBounds(ob.brush.bounds());
  }
  std::vector<const mdl::BezierPatch*> origPatchPtrs;
  origPatchPtrs.reserve(session.origPatches.size());
  for (const auto& op : session.origPatches)
  {
    origPatchPtrs.push_back(&op.patch);
    addOrigBounds(op.patch.bounds());
  }
  if (!origBounds)
  {
    m_keyboardSession.reset();
    return false;
  }

  // If vertex handle is at zero offset, re-resolve spine for this delta's direction
  if (!session.isFaceHandle && vm::is_zero(session.cumulativeOffset, 1e-6))
  {
    session.origNormal = resolveVertexSpineNormal(session.origCenter, delta, *origBounds);
  }

  const double gridStep = mdl::Grid::actualSize(map.grid().size());
  const auto metrics = computeAxisMetricsFromGeometry(
    origBrushPtrs, origPatchPtrs, session.origCenter, *session.origNormal, gridStep);
  if (!metrics)
  {
    return false;
  }

  const vm::vec3d prevOffset = session.cumulativeOffset;
  const vm::vec3d nextOffset = prevOffset + delta;
  const auto spec = computeBendSpecFromOffset(*metrics, nextOffset);

  const bool returningToOriginal = !spec && !vm::is_zero(prevOffset, 1e-6);
  if (!spec && !returningToOriginal)
  {
    return false;
  }

  const auto mapFormat = map.worldNode().mapFormat();
  const auto& worldBounds = map.worldBounds();

  std::vector<std::pair<mdl::Node*, std::vector<std::unique_ptr<mdl::BrushNode>>>>
    newBrushesByParent;
  std::vector<std::pair<mdl::Node*, std::unique_ptr<mdl::PatchNode>>> newPatchesByParent;

  if (returningToOriginal)
  {
    for (const auto& ob : session.origBrushes)
    {
      auto* parent = ob.parent ? ob.parent : &mdl::parentForNodes(map);
      std::vector<std::unique_ptr<mdl::BrushNode>> vec;
      vec.push_back(std::make_unique<mdl::BrushNode>(ob.brush));
      newBrushesByParent.emplace_back(parent, std::move(vec));
    }
    for (const auto& op : session.origPatches)
    {
      auto* parent = op.parent ? op.parent : &mdl::parentForNodes(map);
      auto patchCopy = op.patch;
      patchCopy.setMaterial(const_cast<gl::Material*>(op.patch.material()));
      newPatchesByParent.emplace_back(
        parent, std::make_unique<mdl::PatchNode>(std::move(patchCopy)));
    }
  }
  else
  {
    for (const auto& ob : session.origBrushes)
    {
      auto slabs = mdl::bendBrush(
        ob.brush, *spec, m_slices, m_snapToGrid, gridStep, mapFormat, worldBounds);
      if (slabs.empty())
      {
        return false;
      }
      auto* parent = ob.parent ? ob.parent : &mdl::parentForNodes(map);
      std::vector<std::unique_ptr<mdl::BrushNode>> vec;
      vec.reserve(slabs.size());
      for (auto& slab : slabs)
      {
        vec.push_back(std::make_unique<mdl::BrushNode>(std::move(slab)));
      }
      newBrushesByParent.emplace_back(parent, std::move(vec));
    }
    for (const auto& op : session.origPatches)
    {
      auto bent =
        mdl::bendPatch(op.patch, *spec, m_snapToGrid, gridStep, worldBounds);
      if (bent.is_error())
      {
        return false;
      }
      auto* parent = op.parent ? op.parent : &mdl::parentForNodes(map);
      auto bentPatch = std::move(bent).value();
      bentPatch.setMaterial(const_cast<gl::Material*>(op.patch.material()));
      newPatchesByParent.emplace_back(
        parent, std::make_unique<mdl::PatchNode>(std::move(bentPatch)));
    }
  }

  // Check if we can update 1-to-1 in place (no brush count change)
  size_t totalNewBrushes = 0u;
  for (const auto& [_, vec] : newBrushesByParent)
  {
    totalNewBrushes += vec.size();
  }
  const bool canUpdateInPlace =
    totalNewBrushes == session.origBrushes.size()
    && session.currentNodes.size() == session.origBrushes.size() + session.origPatches.size();

  const auto guard = kdl::set_temp{m_applyingKeyboardBend};
  auto transaction = mdl::Transaction{map, "Bend Geometry"};
  bool ok = true;
  std::vector<mdl::Node*> addedNodes;

  if (canUpdateInPlace)
  {
    std::vector<std::pair<mdl::Node*, mdl::NodeContents>> updates;
    updates.reserve(session.currentNodes.size());
    size_t idx = 0u;
    for (auto& [_, vec] : newBrushesByParent)
    {
      updates.emplace_back(
        session.currentNodes[idx++], mdl::NodeContents{vec[0]->brush()});
    }
    for (auto& [_, patchNode] : newPatchesByParent)
    {
      updates.emplace_back(
        session.currentNodes[idx++], mdl::NodeContents{patchNode->patch()});
    }
    ok = mdl::updateNodeContents(map, "Bend Geometry", std::move(updates));
  }
  else
  {
    kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>> nodesToAdd;
    size_t expectedAdded = 0u;
    for (auto& [parent, vec] : newBrushesByParent)
    {
      auto& dest = nodesToAdd[parent];
      for (auto& ptr : vec)
      {
        dest.push_back(ptr.release());
        ++expectedAdded;
      }
    }
    for (auto& [parent, ptr] : newPatchesByParent)
    {
      nodesToAdd[parent].push_back(ptr.release());
      ++expectedAdded;
    }

    const auto toRemove = session.currentNodes;
    mdl::deselectAll(map);
    const auto added = mdl::addNodes(map, nodesToAdd);
    if (added.size() != expectedAdded)
    {
      ok = false;
    }
    else
    {
      mdl::removeNodes(map, toRemove);
      mdl::selectNodes(map, added);
      addedNodes = added;
    }
  }

  if (!ok)
  {
    transaction.cancel();
    return false;
  }

  if (!transaction.commit())
  {
    return false;
  }

  if (!addedNodes.empty())
  {
    session.currentNodes = std::move(addedNodes);
  }
  session.cumulativeOffset = returningToOriginal ? vm::vec3d{0, 0, 0} : nextOffset;

  // Update visual handle highlight to track the bent tip
  if (session.isFaceHandle && m_selectedFaceHandle)
  {
    m_selectedFaceHandle->center =
      returningToOriginal
        ? session.origCenter
        : mdl::evaluateCantileverBendPoint(*spec, session.origCenter);
  }
  else if (!session.isFaceHandle)
  {
    m_selectedVertices.clear();
    m_selectedVertices.reserve(session.origSelectedVertices.size());
    for (const auto& origV : session.origSelectedVertices)
    {
      m_selectedVertices.push_back(
        returningToOriginal ? origV : mdl::evaluateCantileverBendPoint(*spec, origV));
    }
  }

  refreshViews();
  return true;
}

bool BendTool::initBendAxis(const vm::vec3d& center, const vm::vec3d& normal)
{
  const auto& map = m_document.map();
  const auto& selection = map.selection();
  if (!selection.hasOnlyGeometryNodes())
  {
    return false;
  }

  std::vector<const mdl::Brush*> brushes;
  for (const auto* bn : selection.brushes)
  {
    if (bn)
    {
      brushes.push_back(&bn->brush());
    }
  }
  std::vector<const mdl::BezierPatch*> patches;
  for (const auto* pn : selection.patches)
  {
    if (pn)
    {
      patches.push_back(&pn->patch());
    }
  }

  const auto metrics = computeAxisMetricsFromGeometry(
    brushes, patches, center, normal, mdl::Grid::actualSize(map.grid().size()));
  if (!metrics)
  {
    return false;
  }

  m_dragStartCenter = center;
  m_dragSpineAxis = metrics->spineAxis;
  m_dragSpanLength = metrics->spanLength;
  m_maxCrossSectionHalf = metrics->maxCrossRadius;
  m_dragAnchor = metrics->anchor;
  m_activeSpec = mdl::BendSpec{
    m_dragAnchor,
    m_dragSpineAxis,
    vm::vec3d{0, 0, 1},
    vm::vec3d{0, 1, 0},
    m_dragSpanLength,
    0.0};
  return true;
}

bool BendTool::beginBend(const vm::vec3d& faceCenter, const vm::vec3d& faceNormal)
{
  m_keyboardSession.reset();
  m_pendingVertexDrag = false;
  if (!initBendAxis(faceCenter, faceNormal))
  {
    return false;
  }

  m_dragging = true;
  clearPreview();
  return true;
}

bool BendTool::beginBendFromSelectedVertices()
{
  const auto& map = m_document.map();
  if (!map.selection().hasOnlyGeometryNodes() || m_selectedVertices.empty())
  {
    return false;
  }

  m_keyboardSession.reset();
  vm::vec3d sum{0, 0, 0};
  for (const auto& v : m_selectedVertices)
  {
    sum = sum + v;
  }
  m_dragStartCenter = sum / static_cast<double>(m_selectedVertices.size());
  m_dragging = true;
  m_pendingVertexDrag = true;
  m_activeSpec = std::nullopt;
  clearPreview();
  return true;
}

void BendTool::updateBend(const vm::vec3d& currentHandlePosition)
{
  if (!m_dragging)
  {
    return;
  }

  const vm::vec3d lateral = currentHandlePosition - m_dragStartCenter;
  if (m_pendingVertexDrag)
  {
    if (vm::length(lateral) <= 1e-4)
    {
      return;
    }
    const auto bounds = m_document.map().selectionBounds();
    if (!bounds)
    {
      return;
    }
    const vm::vec3d spineNormal =
      resolveVertexSpineNormal(m_dragStartCenter, lateral, *bounds);
    if (!initBendAxis(m_dragStartCenter, spineNormal))
    {
      return;
    }
    m_pendingVertexDrag = false;
  }

  const BendAxisMetrics metrics{
    m_dragSpineAxis, m_dragAnchor, m_dragSpanLength, m_maxCrossSectionHalf};
  const auto spec = computeBendSpecFromOffset(metrics, lateral);
  if (!spec)
  {
    m_activeSpec = mdl::BendSpec{
      m_dragAnchor,
      m_dragSpineAxis,
      vm::vec3d{0, 0, 1},
      vm::vec3d{0, 1, 0},
      m_dragSpanLength,
      0.0};
    clearPreview();
    refreshViews();
    return;
  }

  m_activeSpec = *spec;
  updatePreview();
  refreshViews();
}

bool BendTool::commitBend()
{
  const auto resetDrag = kdl::invoke_later{[this]() { m_dragging = false; }};
  m_dragging = true;
  m_pendingVertexDrag = false;
  m_keyboardSession.reset();
  if (!hasPreview())
  {
    m_activeSpec = std::nullopt;
    clearPreview();
    refreshViews();
    return false;
  }

  auto& map = m_document.map();

  std::vector<std::pair<mdl::Node*, mdl::NodeContents>> inPlaceUpdates;
  std::vector<std::pair<mdl::Node*, std::vector<std::unique_ptr<mdl::BrushNode>>>>
    pendingSlabsByParent;
  std::vector<mdl::Node*> nodesToRemove;
  std::vector<mdl::Node*> nodesToSelect;
  bool topologyChanged = false;

  for (auto& [origBrush, slabNodes] : m_previewBrushes)
  {
    if (!origBrush || slabNodes.empty())
    {
      continue;
    }

    if (slabNodes.size() == 1u)
    {
      inPlaceUpdates.emplace_back(origBrush, mdl::NodeContents{slabNodes[0]->brush()});
      nodesToSelect.push_back(origBrush);
    }
    else
    {
      topologyChanged = true;
      auto* parent =
        origBrush->parent() ? origBrush->parent() : &mdl::parentForNodes(map);
      pendingSlabsByParent.emplace_back(parent, std::move(slabNodes));
      nodesToRemove.push_back(origBrush);
    }
  }

  for (auto& [origPatch, previewPatch] : m_previewPatches)
  {
    if (origPatch && previewPatch)
    {
      inPlaceUpdates.emplace_back(origPatch, mdl::NodeContents{previewPatch->patch()});
      nodesToSelect.push_back(origPatch);
    }
  }

  const auto committedSpec = m_activeSpec;
  clearPreview();
  m_activeSpec = std::nullopt;

  if (inPlaceUpdates.empty() && nodesToRemove.empty())
  {
    refreshViews();
    return false;
  }

  auto transaction = mdl::Transaction{map, "Bend Geometry"};
  bool ok = true;
  if (!inPlaceUpdates.empty())
  {
    ok = mdl::updateNodeContents(map, "Bend Geometry", std::move(inPlaceUpdates)) && ok;
  }
  if (ok && topologyChanged && !nodesToRemove.empty())
  {
    kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>> nodesToAdd;
    size_t expectedAdded = 0u;
    for (auto& [parent, slabVec] : pendingSlabsByParent)
    {
      auto& dest = nodesToAdd[parent];
      for (auto& slabPtr : slabVec)
      {
        dest.push_back(slabPtr.release());
        ++expectedAdded;
      }
    }

    mdl::deselectAll(map);
    const auto added = mdl::addNodes(map, nodesToAdd);
    if (added.size() != expectedAdded)
    {
      ok = false;
    }
    else
    {
      mdl::removeNodes(map, nodesToRemove);
      for (auto* node : added)
      {
        nodesToSelect.push_back(node);
      }
      std::erase_if(nodesToSelect, [&](mdl::Node* n) {
        return std::ranges::find(nodesToRemove, n) != nodesToRemove.end();
      });
      if (!nodesToSelect.empty())
      {
        mdl::selectNodes(map, nodesToSelect);
      }
    }
  }

  if (ok)
  {
    ok = transaction.commit();
  }
  else
  {
    transaction.cancel();
  }

  if (ok && !topologyChanged && committedSpec)
  {
    if (m_selectedFaceHandle)
    {
      m_selectedFaceHandle->center =
        mdl::evaluateCantileverBendPoint(*committedSpec, m_selectedFaceHandle->center);
      for (auto& v : m_selectedFaceHandle->vertices)
      {
        v = mdl::evaluateCantileverBendPoint(*committedSpec, v);
      }
    }
    for (auto& v : m_selectedVertices)
    {
      v = mdl::evaluateCantileverBendPoint(*committedSpec, v);
    }
  }
  else if (ok && topologyChanged)
  {
    m_selectedFaceHandle.reset();
    m_selectedVertices.clear();
    m_keyboardSession.reset();
    m_activeSpec = std::nullopt;
    clearPreview();
  }

  refreshViews();
  return ok;
}

void BendTool::cancelBend()
{
  m_dragging = false;
  m_pendingVertexDrag = false;
  m_activeSpec = std::nullopt;
  clearPreview();
  refreshViews();
}

bool BendTool::cancel()
{
  if (m_dragging || hasPreview())
  {
    cancelBend();
    return true;
  }
  if (hasSelectedHandle())
  {
    deselectAllHandles();
    return true;
  }
  return false;
}

void BendTool::updatePreview()
{
  clearPreview();

  if (!m_activeSpec || std::abs(m_activeSpec->totalAngle) <= 1e-6)
  {
    return;
  }

  const auto& map = m_document.map();
  const auto& selection = map.selection();
  const double gridStep = mdl::Grid::actualSize(map.grid().size());
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& worldBounds = map.worldBounds();

  for (auto* brushNode : selection.brushes)
  {
    if (!brushNode || brushNode->locked())
    {
      continue;
    }

    auto slabs = mdl::bendBrush(
      brushNode->brush(),
      *m_activeSpec,
      m_slices,
      m_snapToGrid,
      gridStep,
      mapFormat,
      worldBounds);
    if (!slabs.empty())
    {
      auto& dest =
        m_previewBrushes.emplace_back(brushNode, std::vector<std::unique_ptr<mdl::BrushNode>>{})
          .second;
      for (auto& slab : slabs)
      {
        auto node = std::make_unique<mdl::BrushNode>(std::move(slab));
        m_brushRenderer->addBrush(*node);
        dest.push_back(std::move(node));
      }
    }
  }

  for (auto* patchNode : selection.patches)
  {
    if (!patchNode || patchNode->locked())
    {
      continue;
    }

    mdl::bendPatch(
      patchNode->patch(), *m_activeSpec, m_snapToGrid, gridStep, worldBounds)
      | kdl::transform([&](mdl::BezierPatch bentPatch) {
          auto node = std::make_unique<mdl::PatchNode>(std::move(bentPatch));
          m_patchRenderer->addPatch(*node);
          m_previewPatches.emplace_back(patchNode, std::move(node));
        })
      | kdl::transform_error([](const Error&) {});
  }
}

void BendTool::clearPreview()
{
  m_brushRenderer->clear();
  m_patchRenderer->clear();
  m_previewBrushes.clear();
  m_previewPatches.clear();
}

void BendTool::render(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult) const
{
  if (hasPreview())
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
  const auto& map = m_document.map();
  const auto& selection = map.selection();

  if (!m_dragging)
  {
    std::vector<vm::vec3f> vertexPoints;
    std::vector<vm::vec3f> faceCenters;

    for (const auto* brushNode : selection.brushes)
    {
      if (!brushNode || brushNode->locked() || !map.editorContext().visible(*brushNode))
      {
        continue;
      }
      for (const auto* v : brushNode->brush().vertices())
      {
        vertexPoints.emplace_back(v->position());
      }
      for (const auto& face : brushNode->brush().faces())
      {
        faceCenters.emplace_back(face.boundsCenter());
      }
    }

    for (const auto* patchNode : selection.patches)
    {
      if (!patchNode || patchNode->locked() || !map.editorContext().visible(*patchNode))
      {
        continue;
      }
      for (const auto& cp : patchNode->patch().controlPoints())
      {
        vertexPoints.emplace_back(cp.xyz());
      }
      for (const auto& edgeInfo : mdl::openPatchOuterEdges(*patchNode))
      {
        if (!edgeInfo.polyline.empty())
        {
          faceCenters.emplace_back(edgeInfo.polyline[edgeInfo.polyline.size() / 2u]);
        }
      }
    }

    renderService.setShowOccludedObjectsTransparent();
    if (!vertexPoints.empty())
    {
      renderService.setForegroundColor(RgbaF{0.3f, 0.85f, 1.0f, 0.9f});
      renderService.renderHandles(vertexPoints);
    }
    if (!faceCenters.empty())
    {
      renderService.setForegroundColor(pref(Preferences::HandleColor));
      renderService.renderHandles(faceCenters);
    }

    // Render selected handles prominently
    if (!m_selectedVertices.empty())
    {
      renderService.setShowOccludedObjects();
      renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
      for (const auto& pos : m_selectedVertices)
      {
        renderService.renderHandleHighlight(vm::vec3f{pos});
      }
    }
    if (m_selectedFaceHandle)
    {
      renderService.setShowOccludedObjects();
      renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
      renderService.renderHandleHighlight(vm::vec3f{m_selectedFaceHandle->center});
    }

    using namespace mdl::HitFilters;
    if (const auto& vHit = pickResult.first(type(VertexHandleHitType)); vHit.isMatch())
    {
      const auto& pos = vHit.target<vm::vec3d>();
      renderService.setShowOccludedObjects();
      renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
      renderService.renderHandleHighlight(vm::vec3f{pos});
    }
    else if (const auto& hit = pickResult.first(type(FaceHandleHitType)); hit.isMatch())
    {
      const auto& data = hit.target<BendHandleData>();
      renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
      renderService.renderHandleHighlight(vm::vec3f{data.center});
      renderService.setLineWidth(2.5f);
      if (data.vertices.size() >= 2u)
      {
        std::vector<vm::vec3f> poly;
        poly.reserve(data.vertices.size() + 1u);
        for (const auto& pt : data.vertices)
        {
          poly.emplace_back(pt);
        }
        if (data.brushNode)
        {
          poly.emplace_back(data.vertices.front());
        }
        renderService.renderLineStrip(poly);
      }
    }
  }
  else if (m_activeSpec)
  {
    // Draw live cantilever arc curve from anchor to manipulated face
    std::vector<vm::vec3f> arcPts;
    constexpr size_t ArcSteps = 24u;
    arcPts.reserve(ArcSteps + 1u);
    for (size_t i = 0u; i <= ArcSteps; ++i)
    {
      const double t = static_cast<double>(i) / static_cast<double>(ArcSteps);
      const vm::vec3d spinePt =
        m_activeSpec->anchor + m_activeSpec->spineAxis * (t * m_activeSpec->spanLength);
      arcPts.emplace_back(mdl::evaluateCantileverBendPoint(*m_activeSpec, spinePt));
    }
    renderService.setShowOccludedObjects();
    renderService.setLineWidth(2.5f);
    renderService.setForegroundColor(pref(Preferences::HandleColor));
    renderService.renderLineStrip(arcPts);
    renderService.renderHandle(arcPts.front());
    renderService.renderHandleHighlight(arcPts.back());

    renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    renderService.renderHeadsUp(fmt::format(
      "Bend: {:.1f} deg ({} slices{})",
      vm::to_degrees(m_activeSpec->totalAngle),
      m_slices,
      m_snapToGrid ? ", Grid" : ""));
  }
}

void BendTool::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect(
    this, &BendTool::documentWasLoaded);
  m_notifierConnection += m_document.documentDidChangeNotifier.connect(
    this, &BendTool::documentDidChange);
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    this, &BendTool::selectionDidChange);
  m_notifierConnection += m_document.nodesDidChangeNotifier.connect(
    this, &BendTool::nodesDidChange);
  m_notifierConnection += m_document.nodesWillBeRemovedNotifier.connect(
    this, &BendTool::nodesWillBeRemoved);
  m_notifierConnection += m_document.nodeLockingDidChangeNotifier.connect(
    this, &BendTool::nodeStateDidChange);
  m_notifierConnection += m_document.nodeVisibilityDidChangeNotifier.connect(
    this, &BendTool::nodeStateDidChange);
  m_notifierConnection += m_document.editorContextDidChangeNotifier.connect(
    this, &BendTool::editorContextDidChange);
  m_notifierConnection += m_document.materialCollectionsWillChangeNotifier.connect(
    this, &BendTool::materialCollectionsWillChange);
  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect(
    this, &BendTool::materialCollectionsDidChange);
  m_notifierConnection +=
    m_document.gridDidChangeNotifier.connect(this, &BendTool::gridDidChange);
}

void BendTool::documentWasLoaded()
{
  m_selectedFaceHandle.reset();
  m_selectedVertices.clear();
  m_keyboardSession.reset();
  m_restorePreviewAfterMaterialChange = false;
  cancelBend();
}

void BendTool::documentDidChange()
{
  if (!m_applyingKeyboardBend && !m_dragging)
  {
    m_keyboardSession.reset();
  }
}

void BendTool::selectionDidChange(const mdl::SelectionChange&)
{
  if (!m_applyingKeyboardBend && !m_dragging)
  {
    m_selectedFaceHandle.reset();
    m_selectedVertices.clear();
    m_keyboardSession.reset();
    m_activeSpec = std::nullopt;
    clearPreview();
    refreshViews();
  }
}

void BendTool::nodesDidChange(const std::vector<mdl::Node*>&)
{
  if (!m_applyingKeyboardBend && !m_dragging)
  {
    m_selectedFaceHandle.reset();
    m_selectedVertices.clear();
    m_keyboardSession.reset();
    m_activeSpec = std::nullopt;
    clearPreview();
    refreshViews();
  }
}

void BendTool::nodesWillBeRemoved(const std::vector<mdl::Node*>&)
{
  if (m_applyingKeyboardBend || m_dragging)
  {
    return;
  }
  m_selectedFaceHandle.reset();
  m_selectedVertices.clear();
  m_keyboardSession.reset();
  cancelBend();
}

void BendTool::nodeStateDidChange(const std::vector<mdl::Node*>&)
{
  if (!m_applyingKeyboardBend && !m_dragging)
  {
    m_keyboardSession.reset();
    if (hasPreview())
    {
      clearPreview();
      m_activeSpec = std::nullopt;
    }
    refreshViews();
  }
}

void BendTool::editorContextDidChange()
{
  if (!m_applyingKeyboardBend && !m_dragging)
  {
    m_keyboardSession.reset();
    if (hasPreview())
    {
      clearPreview();
      m_activeSpec = std::nullopt;
    }
    refreshViews();
  }
}

void BendTool::materialCollectionsWillChange()
{
  m_restorePreviewAfterMaterialChange = hasPreview();
  clearPreview();
}

void BendTool::materialCollectionsDidChange()
{
  if (m_restorePreviewAfterMaterialChange)
  {
    m_restorePreviewAfterMaterialChange = false;
    if (m_activeSpec)
    {
      updatePreview();
    }
  }
  refreshViews();
}

void BendTool::gridDidChange()
{
  if (m_snapToGrid && hasPreview() && m_activeSpec)
  {
    updatePreview();
    refreshViews();
  }
}

} // namespace tb::ui

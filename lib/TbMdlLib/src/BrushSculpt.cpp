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

#include "mdl/BrushSculpt.h"

#include "base/Logger.h"
#include "mdl/BezierPatch.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityNode.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/LinkedGroupUtils.h"
#include "mdl/Map.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/NodeTree.h"
#include "mdl/PatchNode.h"
#include "mdl/Selection.h"
#include "mdl/SurfaceAttributes.h"
#include "mdl/Transaction.h"
#include "mdl/UvAttributes.h"
#include "mdl/WorldNode.h"

#include "kd/overload.h"
#include "kd/result.h"
#include "kd/result_fold.h"

#include "vm/bbox.h"
#include "vm/constants.h"
#include "vm/plane.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tb::mdl
{
namespace
{

constexpr double VertexEpsilon = 0.01;
constexpr double FacePaintNormalDotMin = 0.15;
constexpr double MinSculptVertexDistance = 0.5;
constexpr double MinSculptSpan = 0.5;

struct LocalCell
{
  int64_t x = 0;
  int64_t y = 0;
  int64_t z = 0;

  bool operator==(const LocalCell& other) const = default;
};

struct LocalCellHash
{
  size_t operator()(const LocalCell& c) const noexcept
  {
    size_t h = static_cast<size_t>(c.x) * 73856093ULL;
    h ^= static_cast<size_t>(c.y) * 19349663ULL;
    h ^= static_cast<size_t>(c.z) * 83492791ULL;
    return h;
  }
};

LocalCell cellForPoint(const vm::vec3d& p)
{
  return {
    static_cast<int64_t>(std::floor(p.x())),
    static_cast<int64_t>(std::floor(p.y())),
    static_cast<int64_t>(std::floor(p.z()))};
}

uint64_t hashPointAndSeed(const vm::vec3d& p, const uint64_t seed)
{
  const auto x = static_cast<uint64_t>(std::llround(p.x()));
  const auto y = static_cast<uint64_t>(std::llround(p.y()));
  const auto z = static_cast<uint64_t>(std::llround(p.z()));
  uint64_t h = seed ^ (x * 0x9e3779b97f4a7c15ULL);
  h ^= (y * 0xbf58476d1ce4e5b9ULL);
  h ^= (z * 0x94d049bb133111ebULL);
  h ^= (h >> 30);
  h *= 0xbf58476d1ce4e5b9ULL;
  h ^= (h >> 27);
  h *= 0x94d049bb133111ebULL;
  h ^= (h >> 31);
  return h;
}

double deterministicNoiseSigned(const vm::vec3d& p, const uint64_t seed)
{
  const uint64_t h = hashPointAndSeed(p, seed);
  const double u01 = static_cast<double>(h & 0xFFFFFFFFULL) / 4294967295.0;
  return u01 * 2.0 - 1.0;
}

std::vector<vm::vec3d> deduplicatePoints(const std::vector<vm::vec3d>& pts)
{
  std::vector<vm::vec3d> out;
  out.reserve(pts.size());
  for (const auto& p : pts)
  {
    const bool dup = std::ranges::any_of(
      out, [&](const auto& q) { return vm::distance(p, q) <= VertexEpsilon; });
    if (!dup)
    {
      out.push_back(p);
    }
  }
  return out;
}

const std::vector<vm::vec3d>* findSwallowedVertices(
  const BrushGeometry& hull, const std::vector<vm::vec3d>& targets, std::vector<vm::vec3d>& out)
{
  out.clear();
  for (const auto& p : targets)
  {
    if (hull.findClosestVertex(p, VertexEpsilon) == nullptr)
    {
      out.push_back(p);
    }
  }
  return &out;
}

std::optional<Brush> finalizeBrushMaterialPaint(
  Brush brush,
  const std::unordered_set<const BrushVertex*>* /* paintTouched */,
  const vm::vec3d& strokeNormal,
  const std::optional<std::string>& paintMaterial,
  const std::vector<std::pair<vm::vec3d, std::string>>* eraseMaterials,
  const std::optional<std::vector<vm::vec3d>>& sweptPositions = std::nullopt)
{
  if (!paintMaterial && !eraseMaterials)
  {
    return brush;
  }

  for (size_t i = 0u; i < brush.faceCount(); ++i)
  {
    auto& face = brush.face(i);
    if (vm::dot(face.normal(), strokeNormal) <= FacePaintNormalDotMin)
    {
      continue;
    }

    if (sweptPositions && !sweptPositions->empty())
    {
      bool touchesSwept = false;
      for (const auto* v : face.vertices())
      {
        for (const auto& sp : *sweptPositions)
        {
          if (vm::distance(v->position(), sp) <= VertexEpsilon)
          {
            touchesSwept = true;
            break;
          }
        }
        if (touchesSwept)
        {
          break;
        }
      }
      if (!touchesSwept)
      {
        continue;
      }
    }

    if (paintMaterial && !paintMaterial->empty())
    {
      face.setMaterialName(*paintMaterial);
    }
    else if (eraseMaterials)
    {
      const auto center = face.center();
      std::string bestMat;
      double bestDist = std::numeric_limits<double>::max();
      for (const auto& [oldCenter, oldMat] : *eraseMaterials)
      {
        const double d = vm::distance(center, oldCenter);
        if (d < bestDist)
        {
          bestDist = d;
          bestMat = oldMat;
        }
      }
      if (!bestMat.empty() && bestDist <= 512.0)
      {
        face.setMaterialName(bestMat);
      }
    }
  }

  return brush;
}

bool validateSculptedTargets(
  const Brush& origBrush,
  const std::unordered_map<const BrushVertex*, vm::vec3d>& movedVertices,
  const std::vector<vm::vec3d>& targetVerts,
  const vm::bbox3d& worldBounds)
{
  const size_t n = origBrush.vertexCount();
  if (n < 4u || targetVerts.size() != n)
  {
    return false;
  }

  for (const auto& p : targetVerts)
  {
    if (!std::isfinite(p.x()) || !std::isfinite(p.y()) || !std::isfinite(p.z()))
    {
      return false;
    }
    if (!worldBounds.contains(p))
    {
      return false;
    }
  }

  for (size_t i = 0u; i < n; ++i)
  {
    for (size_t j = i + 1u; j < n; ++j)
    {
      if (vm::distance(targetVerts[i], targetVerts[j]) < MinSculptVertexDistance)
      {
        return false;
      }
    }
  }

  const auto& p0 = targetVerts[0];
  size_t i1 = 0u;
  double maxDist1 = 0.0;
  for (size_t i = 1u; i < n; ++i)
  {
    const double d = vm::distance(p0, targetVerts[i]);
    if (d > maxDist1)
    {
      maxDist1 = d;
      i1 = i;
    }
  }
  if (maxDist1 < MinSculptSpan)
  {
    return false;
  }

  const auto e1 = targetVerts[i1] - p0;
  const double lenE1 = vm::length(e1);
  size_t i2 = 0u;
  double maxCross = 0.0;
  for (size_t i = 1u; i < n; ++i)
  {
    const double lineDist = vm::length(vm::cross(e1, targetVerts[i] - p0)) / lenE1;
    if (lineDist > maxCross)
    {
      maxCross = lineDist;
      i2 = i;
    }
  }
  if (maxCross < MinSculptSpan)
  {
    return false;
  }

  const auto spanNormal = vm::normalize(vm::cross(e1, targetVerts[i2] - p0));
  double maxPlaneDist = 0.0;
  for (size_t i = 1u; i < n; ++i)
  {
    maxPlaneDist =
      std::max(maxPlaneDist, std::abs(vm::dot(targetVerts[i] - p0, spanNormal)));
  }
  if (maxPlaneDist < MinSculptSpan)
  {
    return false;
  }

  // Non-inversion check against unmoved faces
  for (const auto& face : origBrush.faces())
  {
    bool anyFaceVertMoved = false;
    for (const auto* fv : face.vertices())
    {
      if (movedVertices.contains(fv))
      {
        anyFaceVertMoved = true;
        break;
      }
    }
    if (anyFaceVertMoved)
    {
      continue;
    }

    for (const auto& [movedPtr, dst] : movedVertices)
    {
      const bool onFace =
        std::ranges::any_of(face.vertices(), [&](const auto* fv) { return fv == movedPtr; });
      if (!onFace && face.boundary().point_distance(dst) >= -0.25)
      {
        return false;
      }
    }
  }

  // Triangle orientation preservation wrt brush centroid
  vm::vec3d origCentroid{0.0, 0.0, 0.0};
  for (const auto* v : origBrush.vertices())
  {
    origCentroid = origCentroid + v->position();
  }
  origCentroid = origCentroid / static_cast<double>(n);

  vm::vec3d newCentroid{0.0, 0.0, 0.0};
  for (const auto& p : targetVerts)
  {
    newCentroid = newCentroid + p;
  }
  newCentroid = newCentroid / static_cast<double>(n);

  const auto mappedPos = [&](const BrushVertex* v) {
    if (const auto it = movedVertices.find(v); it != movedVertices.end())
    {
      return it->second;
    }
    return v->position();
  };

  for (const auto& face : origBrush.faces())
  {
    if (face.vertexCount() != 3u)
    {
      continue;
    }
    std::array<vm::vec3d, 3> o{};
    std::array<vm::vec3d, 3> d{};
    size_t k = 0u;
    for (const auto* fv : face.vertices())
    {
      o[k] = fv->position();
      d[k] = mappedPos(fv);
      ++k;
    }
    const auto origCross = vm::cross(o[1] - o[0], o[2] - o[0]);
    const auto newCross = vm::cross(d[1] - d[0], d[2] - d[0]);
    if (vm::is_zero(newCross, 1e-6))
    {
      return false;
    }
    const double origSign = vm::dot(origCross, o[0] - origCentroid);
    const double newSign = vm::dot(newCross, d[0] - newCentroid);
    if ((origSign > 0.0 && newSign <= 0.25) || (origSign < 0.0 && newSign >= -0.25))
    {
      return false;
    }
  }

  return true;
}

void collectSelectedBrushVertexClusters(
  const WorldNode& worldNode,
  const EditorContext& editorContext,
  const vm::bbox3d& queryBounds,
  const vm::vec3d& strokeNormal,
  std::vector<vm::vec3d>& outClusterPositions,
  std::vector<std::vector<BrushNode*>>& outClusterBrushes,
  std::vector<bool>& outClusterSharedWithUnselected,
  std::vector<bool>& outClusterFacesStrokeNormal,
  std::unordered_map<BrushNode*, std::vector<std::pair<const BrushVertex*, size_t>>>&
    outBrushVertToCluster)
{
  outClusterPositions.clear();
  outClusterBrushes.clear();
  outClusterSharedWithUnselected.clear();
  outClusterFacesStrokeNormal.clear();
  outBrushVertToCluster.clear();

  std::unordered_map<LocalCell, std::vector<size_t>, LocalCellHash> cellBuckets;
  const auto searchBounds = queryBounds.expand(VertexEpsilon * 2.0);
  const auto candidates = worldNode.nodeTree().find_intersectors(searchBounds);

  // Pass 1: register clusters from visible selected brushes inside queryBounds
  for (auto* node : candidates)
  {
    auto* brushNode = dynamic_cast<BrushNode*>(node);
    if (!brushNode || !brushNode->selected() || !editorContext.visible(*brushNode)
        || brushNode->locked())
    {
      continue;
    }

    auto& vertMap = outBrushVertToCluster[brushNode];
    for (const auto* vertex : brushNode->brush().vertices())
    {
      const auto& pos = vertex->position();
      if (!queryBounds.contains(pos))
      {
        continue;
      }

      const auto cMin = cellForPoint(pos - vm::vec3d::fill(VertexEpsilon * 2.0));
      const auto cMax = cellForPoint(pos + vm::vec3d::fill(VertexEpsilon * 2.0));
      std::optional<size_t> matchedCluster;
      for (int64_t cx = cMin.x; cx <= cMax.x && !matchedCluster; ++cx)
      {
        for (int64_t cy = cMin.y; cy <= cMax.y && !matchedCluster; ++cy)
        {
          for (int64_t cz = cMin.z; cz <= cMax.z && !matchedCluster; ++cz)
          {
            if (const auto it = cellBuckets.find(LocalCell{cx, cy, cz});
                it != cellBuckets.end())
            {
              for (const size_t idx : it->second)
              {
                if (vm::distance(outClusterPositions[idx], pos) <= VertexEpsilon)
                {
                  matchedCluster = idx;
                  break;
                }
              }
            }
          }
        }
      }

      if (!matchedCluster)
      {
        matchedCluster = outClusterPositions.size();
        outClusterPositions.push_back(pos);
        outClusterBrushes.emplace_back();
        outClusterSharedWithUnselected.push_back(false);
        outClusterFacesStrokeNormal.push_back(false);
        cellBuckets[cellForPoint(pos)].push_back(*matchedCluster);
      }

      if (!outClusterFacesStrokeNormal[*matchedCluster])
      {
        for (const auto* incFace : brushNode->brush().incidentFaces(vertex))
        {
          if (vm::dot(incFace->normal(), strokeNormal) > FacePaintNormalDotMin)
          {
            outClusterFacesStrokeNormal[*matchedCluster] = true;
            break;
          }
        }
      }

      auto& owningBrushes = outClusterBrushes[*matchedCluster];
      if (std::ranges::find(owningBrushes, brushNode) == owningBrushes.end())
      {
        owningBrushes.push_back(brushNode);
      }
      vertMap.emplace_back(vertex, *matchedCluster);
    }
  }

  // Pass 2: check unselected / hidden / locked brushes and patches touching any gathered cluster
  const auto lockClusterAtPoint = [&](const vm::vec3d& pos) {
    const auto cMin = cellForPoint(pos - vm::vec3d::fill(VertexEpsilon * 2.0));
    const auto cMax = cellForPoint(pos + vm::vec3d::fill(VertexEpsilon * 2.0));
    for (int64_t cx = cMin.x; cx <= cMax.x; ++cx)
    {
      for (int64_t cy = cMin.y; cy <= cMax.y; ++cy)
      {
        for (int64_t cz = cMin.z; cz <= cMax.z; ++cz)
        {
          if (const auto it = cellBuckets.find(LocalCell{cx, cy, cz});
              it != cellBuckets.end())
          {
            for (const size_t idx : it->second)
            {
              if (vm::distance(outClusterPositions[idx], pos) <= VertexEpsilon)
              {
                outClusterSharedWithUnselected[idx] = true;
              }
            }
          }
        }
      }
    }
  };

  for (auto* node : candidates)
  {
    if (const auto* brushNode = dynamic_cast<const BrushNode*>(node))
    {
      const bool movableOwner =
        brushNode->selected() && editorContext.visible(*brushNode) && !brushNode->locked();
      if (movableOwner)
      {
        continue;
      }

      for (const auto* vertex : brushNode->brush().vertices())
      {
        lockClusterAtPoint(vertex->position());
      }
    }
    else if (const auto* patchNode = dynamic_cast<const PatchNode*>(node))
    {
      const bool movableOwner =
        patchNode->selected() && editorContext.visible(*patchNode) && !patchNode->locked();
      if (movableOwner)
      {
        continue;
      }

      for (const auto& cp : patchNode->patch().controlPoints())
      {
        lockClusterAtPoint(cp.xyz());
      }
    }
  }
}

vm::vec3d roundPointToGrid(const vm::vec3d& point, const double gridStep)
{
  const double step = std::max(1e-3, gridStep);
  return vm::vec3d{
    std::round(point.x() / step) * step,
    std::round(point.y() / step) * step,
    std::round(point.z() / step) * step};
}

std::vector<BrushNode*> selectedBrushNodesForPaint(
  const WorldNode& worldNode,
  const EditorContext& editorContext,
  const SculptFrame& frame,
  const double radius,
  const SculptShape shape)
{
  const auto queryBounds =
    vm::bbox3d{frame.center - vm::vec3d::fill(radius + 64.0), frame.center + vm::vec3d::fill(radius + 64.0)};
  std::vector<BrushNode*> result;
  for (auto* node : worldNode.nodeTree().find_intersectors(queryBounds))
  {
    auto* brushNode = dynamic_cast<BrushNode*>(node);
    if (!brushNode || !brushNode->selected() || !editorContext.visible(*brushNode)
        || brushNode->locked())
    {
      continue;
    }

    bool touchesShape = false;
    for (const auto& face : brushNode->brush().faces())
    {
      if (vm::dot(face.normal(), frame.normal) <= FacePaintNormalDotMin)
      {
        continue;
      }
      for (const auto* v : face.vertices())
      {
        const vm::vec3d rel = v->position() - frame.center;
        const double u = vm::dot(rel, frame.tangent) / radius;
        const double vCoord = vm::dot(rel, frame.bitangent) / radius;
        if (sculptShapeNormalizedDistance(shape, u, vCoord) <= 1.0)
        {
          touchesShape = true;
          break;
        }
      }
      if (touchesShape)
      {
        break;
      }
    }
    if (touchesShape)
    {
      result.push_back(brushNode);
    }
  }
  return result;
}

struct PatchCtrlRef
{
  size_t row = 0u;
  size_t col = 0u;
  size_t clusterIdx = 0u;
};

vm::vec3d estimatePatchControlPointNormal(
  const BezierPatch& patch, const size_t r, const size_t c)
{
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  const vm::vec3d p = patch.controlPoint(r, c).xyz();
  vm::vec3d sum{0.0, 0.0, 0.0};

  const auto addQuad = [&](const int dr, const int dc) {
    const auto nr = static_cast<std::ptrdiff_t>(r) + dr;
    const auto nc = static_cast<std::ptrdiff_t>(c) + dc;
    if (
      nr < 0 || nr >= static_cast<std::ptrdiff_t>(rows) || nc < 0
      || nc >= static_cast<std::ptrdiff_t>(cols))
    {
      return;
    }
    const vm::vec3d pRow = patch.controlPoint(static_cast<size_t>(nr), c).xyz() - p;
    const vm::vec3d pCol = patch.controlPoint(r, static_cast<size_t>(nc)).xyz() - p;
    const vm::vec3d n = (dr * dc > 0) ? vm::cross(pRow, pCol) : vm::cross(pCol, pRow);
    if (vm::squared_length(n) > 1e-12)
    {
      sum = sum + vm::normalize(n);
    }
  };

  addQuad(-1, -1);
  addQuad(-1, +1);
  addQuad(+1, -1);
  addQuad(+1, +1);

  return vm::squared_length(sum) > 1e-12 ? vm::normalize(sum) : vm::vec3d{0.0, 0.0, 0.0};
}

void collectSelectedPatchClusters(
  const Map& map,
  const vm::bbox3d& queryBounds,
  const vm::vec3d& strokeNormal,
  std::vector<vm::vec3d>& ioClusterPositions,
  std::vector<bool>& ioClusterSharedWithUnselected,
  std::vector<bool>& ioClusterFacesStrokeNormal,
  std::vector<std::vector<size_t>>& ioClusterNeighbors,
  std::unordered_map<PatchNode*, std::vector<PatchCtrlRef>>& outPatchCtrlToCluster)
{
  outPatchCtrlToCluster.clear();
  const auto selectedPatches = map.selection().allPatches();
  if (selectedPatches.empty())
  {
    return;
  }

  const auto& editorContext = map.editorContext();
  const auto searchBounds = queryBounds.expand(VertexEpsilon * 2.0);
  const size_t patchClusterStart = ioClusterPositions.size();
  std::unordered_map<LocalCell, std::vector<size_t>, LocalCellHash> cellBuckets;
  for (size_t i = 0u; i < patchClusterStart; ++i)
  {
    cellBuckets[cellForPoint(ioClusterPositions[i])].push_back(i);
  }

  std::unordered_set<const PatchNode*> movablePatches;
  for (auto* patchNode : selectedPatches)
  {
    if (
      !patchNode || !editorContext.visible(*patchNode) || patchNode->locked()
      || !patchNode->logicalBounds().intersects(searchBounds))
    {
      continue;
    }
    movablePatches.insert(patchNode);

    const auto& patch = patchNode->patch();
    const size_t rows = patch.pointRowCount();
    const size_t cols = patch.pointColumnCount();
    auto& refs = outPatchCtrlToCluster[patchNode];
    std::vector<std::optional<size_t>> rcCluster(rows * cols, std::nullopt);

    // Compute per-point normals and check whether any point in queryBounds faces
    // +strokeNormal. On closed/curved patches (cylinders, spheres, arches), front points
    // face +strokeNormal so back-wall points are filtered out. On single-sided flat sheets
    // sculpted from behind (where zero points face +strokeNormal), allow the facing side.
    std::vector<vm::vec3d> localNormals(rows * cols, vm::vec3d{0.0, 0.0, 0.0});
    bool anyFrontFacing = false;
    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        const vm::vec3d pos = patch.controlPoint(r, c).xyz();
        if (!queryBounds.contains(pos))
        {
          continue;
        }
        const auto n = estimatePatchControlPointNormal(patch, r, c);
        localNormals[r * cols + c] = n;
        if (vm::squared_length(n) <= 1e-12 || vm::dot(n, strokeNormal) > FacePaintNormalDotMin)
        {
          anyFrontFacing = true;
        }
      }
    }
    const vm::vec3d effectiveStrokeNormal = anyFrontFacing ? strokeNormal : -strokeNormal;

    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        const vm::vec3d pos = patch.controlPoint(r, c).xyz();
        if (!queryBounds.contains(pos))
        {
          continue;
        }

        const auto& localNormal = localNormals[r * cols + c];
        const bool facesStroke =
          vm::squared_length(localNormal) <= 1e-12
          || vm::dot(localNormal, effectiveStrokeNormal) > FacePaintNormalDotMin;

        const auto cMin = cellForPoint(pos - vm::vec3d::fill(VertexEpsilon * 2.0));
        const auto cMax = cellForPoint(pos + vm::vec3d::fill(VertexEpsilon * 2.0));
        std::optional<size_t> matchedCluster;
        for (int64_t cx = cMin.x; cx <= cMax.x && !matchedCluster; ++cx)
        {
          for (int64_t cy = cMin.y; cy <= cMax.y && !matchedCluster; ++cy)
          {
            for (int64_t cz = cMin.z; cz <= cMax.z && !matchedCluster; ++cz)
            {
              if (const auto it = cellBuckets.find(LocalCell{cx, cy, cz});
                  it != cellBuckets.end())
              {
                for (const size_t idx : it->second)
                {
                  if (vm::distance(ioClusterPositions[idx], pos) <= VertexEpsilon)
                  {
                    matchedCluster = idx;
                    break;
                  }
                }
              }
            }
          }
        }

        if (!matchedCluster)
        {
          matchedCluster = ioClusterPositions.size();
          ioClusterPositions.push_back(pos);
          ioClusterSharedWithUnselected.push_back(false);
          ioClusterFacesStrokeNormal.push_back(facesStroke);
          ioClusterNeighbors.emplace_back();
          cellBuckets[cellForPoint(pos)].push_back(*matchedCluster);
        }
        else if (facesStroke)
        {
          ioClusterFacesStrokeNormal[*matchedCluster] = true;
        }

        rcCluster[r * cols + c] = *matchedCluster;
        refs.push_back(PatchCtrlRef{r, c, *matchedCluster});
      }
    }

    auto linkNbr = [&](const size_t cA, const size_t cB) {
      if (cA != cB)
      {
        ioClusterNeighbors[cA].push_back(cB);
        ioClusterNeighbors[cB].push_back(cA);
      }
    };
    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        const auto cCur = rcCluster[r * cols + c];
        if (!cCur)
        {
          continue;
        }
        if (r + 1u < rows)
        {
          if (const auto cDown = rcCluster[(r + 1u) * cols + c])
          {
            linkNbr(*cCur, *cDown);
          }
        }
        if (c + 1u < cols)
        {
          if (const auto cRight = rcCluster[r * cols + (c + 1u)])
          {
            linkNbr(*cCur, *cRight);
          }
        }
      }
    }
  }

  if (ioClusterPositions.size() == patchClusterStart)
  {
    return;
  }

  // Lock control points shared with unselected / hidden / locked patches OR brushes
  const auto lockPatchClusterAtPoint = [&](const vm::vec3d& pos) {
    const auto cMin = cellForPoint(pos - vm::vec3d::fill(VertexEpsilon * 2.0));
    const auto cMax = cellForPoint(pos + vm::vec3d::fill(VertexEpsilon * 2.0));
    for (int64_t cx = cMin.x; cx <= cMax.x; ++cx)
    {
      for (int64_t cy = cMin.y; cy <= cMax.y; ++cy)
      {
        for (int64_t cz = cMin.z; cz <= cMax.z; ++cz)
        {
          if (const auto it = cellBuckets.find(LocalCell{cx, cy, cz});
              it != cellBuckets.end())
          {
            for (const size_t idx : it->second)
            {
              if (vm::distance(ioClusterPositions[idx], pos) <= VertexEpsilon)
              {
                ioClusterSharedWithUnselected[idx] = true;
              }
            }
          }
        }
      }
    }
  };

  for (auto* node : map.worldNode().nodeTree().find_intersectors(searchBounds))
  {
    if (const auto* otherPatch = dynamic_cast<const PatchNode*>(node))
    {
      if (movablePatches.contains(otherPatch))
      {
        continue;
      }
      for (const auto& cp : otherPatch->patch().controlPoints())
      {
        lockPatchClusterAtPoint(cp.xyz());
      }
    }
    else if (const auto* otherBrush = dynamic_cast<const BrushNode*>(node))
    {
      const bool movableBrush =
        otherBrush->selected() && editorContext.visible(*otherBrush) && !otherBrush->locked();
      if (movableBrush)
      {
        continue;
      }
      for (const auto* v : otherBrush->brush().vertices())
      {
        lockPatchClusterAtPoint(v->position());
      }
    }
  }
}

std::vector<PatchNode*> selectedPatchNodesForPaint(
  const Map& map,
  const SculptFrame& frame,
  const double radius,
  const SculptShape shape)
{
  const auto queryBounds =
    vm::bbox3d{frame.center - vm::vec3d::fill(radius + 64.0), frame.center + vm::vec3d::fill(radius + 64.0)};
  const auto& editorContext = map.editorContext();
  std::vector<PatchNode*> result;
  for (auto* patchNode : map.selection().allPatches())
  {
    if (
      !patchNode || !editorContext.visible(*patchNode) || patchNode->locked()
      || !patchNode->logicalBounds().intersects(queryBounds))
    {
      continue;
    }

    auto hitsBrush = [&](const vm::vec3d& p) {
      const vm::vec3d rel = p - frame.center;
      const double u = vm::dot(rel, frame.tangent) / radius;
      const double vCoord = vm::dot(rel, frame.bitangent) / radius;
      return sculptShapeNormalizedDistance(shape, u, vCoord) <= 1.0;
    };

    // a tool internal: dense even samples of the true Bezier curve (8 a surface each
    // way, what the display grid used to be), not the game's surface, which the display
    // grid now follows and which may be one quad a surface
    bool matched = false;
    for (const auto& pt :
         patchNode->patch().evaluate(DefaultPatchGridSubdivisionsPerSurface))
    {
      if (hitsBrush(pt.xyz()))
      {
        matched = true;
        break;
      }
    }
    if (!matched)
    {
      for (const auto& cp : patchNode->patch().controlPoints())
      {
        if (hitsBrush(cp.xyz()))
        {
          matched = true;
          break;
        }
      }
    }
    if (matched)
    {
      result.push_back(patchNode);
    }
  }
  return result;
}

} // namespace

SculptFrame makeSculptFrame(const vm::vec3d& center, const vm::vec3d& normal)
{
  const vm::vec3d n = vm::is_zero(normal, 1e-6) ? vm::vec3d{0.0, 0.0, 1.0} : vm::normalize(normal);
  const vm::vec3d ref =
    std::abs(n.z()) < 0.9 ? vm::vec3d{0.0, 0.0, 1.0} : vm::vec3d{1.0, 0.0, 0.0};
  const vm::vec3d t = vm::normalize(vm::cross(ref, n));
  const vm::vec3d b = vm::normalize(vm::cross(n, t));
  return SculptFrame{center, n, t, b};
}

vm::vec3d sculptPlaneMoveAxis(const vm::vec3d& faceNormal, const SculptOperation op)
{
  const vm::vec3d n =
    vm::is_zero(faceNormal, 1e-6) ? vm::vec3d{0.0, 0.0, 1.0} : vm::normalize(faceNormal);
  const double zThreshold = (op == SculptOperation::Ramp) ? 0.15 : 0.1;
  if (std::abs(n.z()) >= zThreshold)
  {
    return vm::vec3d{0.0, 0.0, n.z() >= 0.0 ? 1.0 : -1.0};
  }
  if (std::abs(n.x()) >= std::abs(n.y()))
  {
    return vm::vec3d{n.x() >= 0.0 ? 1.0 : -1.0, 0.0, 0.0};
  }
  return vm::vec3d{0.0, n.y() >= 0.0 ? 1.0 : -1.0, 0.0};
}

SculptFrame sculptStrokeFrame(const SculptFrame& startFrame, const SculptOperation op)
{
  if (op == SculptOperation::Level)
  {
    return makeSculptFrame(startFrame.center, sculptPlaneMoveAxis(startFrame.normal, op));
  }
  return startFrame;
}

double sculptShapeNormalizedDistance(
  const SculptShape shape, const double u, const double v)
{
  switch (shape)
  {
  case SculptShape::Circle:
    return std::hypot(u, v);
  case SculptShape::Square:
    return std::max(std::abs(u), std::abs(v));
  case SculptShape::Oval:
    return std::hypot(u, v / 0.6);
  case SculptShape::Triangle:
    return std::max(-2.0 * v, std::sqrt(3.0) * std::abs(u) + v);
  case SculptShape::Hexagon:
    return std::max(std::abs(v), 0.5 * (std::sqrt(3.0) * std::abs(u) + std::abs(v)))
           * (2.0 / std::sqrt(3.0));
  case SculptShape::Trapezoid: {
    const double topRatio = std::max(0.0, v / 0.75);
    const double botRatio = std::max(0.0, -v / 0.75);
    const double sideRatio = std::max(0.0, (std::abs(u) + 0.3 * v) / 0.775);
    return std::max({topRatio, botRatio, sideRatio});
  }
  }
  return std::hypot(u, v);
}

std::vector<vm::vec2d> sculptShapeOutline2D(
  const SculptShape shape, const size_t circleSegments)
{
  std::vector<vm::vec2d> pts;
  switch (shape)
  {
  case SculptShape::Square:
    pts = {{-1.0, -1.0}, {1.0, -1.0}, {1.0, 1.0}, {-1.0, 1.0}};
    break;
  case SculptShape::Triangle: {
    const double hw = std::sqrt(3.0) * 0.5;
    pts = {{0.0, 1.0}, {-hw, -0.5}, {hw, -0.5}};
    break;
  }
  case SculptShape::Hexagon: {
    const double s3 = std::sqrt(3.0) * 0.5;
    pts = {{1.0, 0.0}, {0.5, s3}, {-0.5, s3}, {-1.0, 0.0}, {-0.5, -s3}, {0.5, -s3}};
    break;
  }
  case SculptShape::Trapezoid:
    pts = {{-1.0, -0.75}, {1.0, -0.75}, {0.55, 0.75}, {-0.55, 0.75}};
    break;
  case SculptShape::Oval: {
    const size_t segs = std::max<size_t>(12u, circleSegments);
    pts.reserve(segs);
    for (size_t i = 0u; i < segs; ++i)
    {
      const double a = (static_cast<double>(i) / static_cast<double>(segs)) * vm::Cd::two_pi();
      pts.emplace_back(std::cos(a), 0.6 * std::sin(a));
    }
    break;
  }
  case SculptShape::Circle: {
    const size_t segs = std::max<size_t>(12u, circleSegments);
    pts.reserve(segs);
    for (size_t i = 0u; i < segs; ++i)
    {
      const double a = (static_cast<double>(i) / static_cast<double>(segs)) * vm::Cd::two_pi();
      pts.emplace_back(std::cos(a), std::sin(a));
    }
    break;
  }
  }
  return pts;
}

double sculptFalloff(const double normalizedDist, const double size)
{
  if (normalizedDist <= 0.0)
  {
    return 1.0;
  }
  if (normalizedDist >= 1.0)
  {
    return 0.0;
  }
  const double base = 0.5 * (1.0 + std::cos(vm::Cd::pi() * normalizedDist));
  const double logExp = 1.0 + std::log2(std::max(1.0, size / 64.0)) * 0.75;
  return std::pow(base, logExp);
}

double sculptPlaneFalloff(const double normalizedDist)
{
  if (normalizedDist <= 0.65)
  {
    return 1.0;
  }
  if (normalizedDist >= 1.0)
  {
    return 0.0;
  }
  const double t = (normalizedDist - 0.65) / 0.35;
  return 0.5 * (1.0 + std::cos(vm::Cd::pi() * t));
}

vm::vec3d snapPointToGrid(const vm::vec3d& point, const double gridStep)
{
  return roundPointToGrid(point, gridStep);
}

SculptFrame snapSculptFrameToGrid(const SculptFrame& frame, const double gridStep)
{
  const double step = std::max(1e-3, gridStep);
  const vm::vec3d n =
    vm::is_zero(frame.normal, 1e-6) ? vm::vec3d{0.0, 0.0, 1.0} : vm::normalize(frame.normal);
  vm::vec3d snapped = frame.center;

  if (std::abs(n.z()) >= 0.25)
  {
    const double sx = std::round(frame.center.x() / step) * step;
    const double sy = std::round(frame.center.y() / step) * step;
    const double sz =
      frame.center.z()
      - (n.x() * (sx - frame.center.x()) + n.y() * (sy - frame.center.y())) / n.z();
    snapped = vm::vec3d{sx, sy, sz};
  }
  else if (std::abs(n.x()) >= std::abs(n.y()))
  {
    const double sy = std::round(frame.center.y() / step) * step;
    const double sz = std::round(frame.center.z() / step) * step;
    const double sx =
      frame.center.x()
      - (n.y() * (sy - frame.center.y()) + n.z() * (sz - frame.center.z())) / n.x();
    snapped = vm::vec3d{sx, sy, sz};
  }
  else
  {
    const double sx = std::round(frame.center.x() / step) * step;
    const double sz = std::round(frame.center.z() / step) * step;
    const double sy =
      frame.center.y()
      - (n.x() * (sx - frame.center.x()) + n.z() * (sz - frame.center.z())) / n.y();
    snapped = vm::vec3d{sx, sy, sz};
  }

  return SculptFrame{snapped, frame.normal, frame.tangent, frame.bitangent};
}

SculptBrushResult rebuildOrSplitSculptedBrush(
  const Brush& origBrush,
  const std::unordered_map<const BrushVertex*, vm::vec3d>& movedVertices,
  const MapFormat /* mapFormat */,
  const vm::bbox3d& worldBounds,
  const bool uvLock,
  const vm::vec3d& strokeNormal,
  const std::optional<std::string>& paintMaterial,
  const std::vector<std::pair<vm::vec3d, std::string>>* eraseMaterials,
  const std::unordered_set<const BrushVertex*>* paintTouchedVertices)
{
  SculptBrushResult out;
  std::vector<vm::vec3d> targetVerts;
  targetVerts.reserve(origBrush.vertexCount());
  std::vector<std::pair<vm::vec3d, vm::vec3d>> oldToNew;
  oldToNew.reserve(origBrush.vertexCount());

  for (const auto* v : origBrush.vertices())
  {
    const auto it = movedVertices.find(v);
    const vm::vec3d dst = (it != movedVertices.end()) ? it->second : v->position();
    targetVerts.push_back(dst);
    if (it != movedVertices.end())
    {
      oldToNew.emplace_back(v->position(), dst);
    }
  }

  if (!validateSculptedTargets(origBrush, movedVertices, targetVerts, worldBounds))
  {
    out.becameNonConvex = true;
    return out;
  }

  const auto uniqueTargets = deduplicatePoints(targetVerts);
  BrushGeometry hull{uniqueTargets};
  if (
    !hull.polyhedron() || !worldBounds.contains(hull.bounds())
    || hull.vertexCount() != uniqueTargets.size())
  {
    out.becameNonConvex = true;
    return out;
  }

  std::vector<vm::vec3d> swallowed;
  findSwallowedVertices(hull, uniqueTargets, swallowed);
  if (!swallowed.empty())
  {
    out.becameNonConvex = true;
    return out;
  }

  std::optional<std::vector<vm::vec3d>> sweptTargetVerts;
  if (paintTouchedVertices)
  {
    std::vector<vm::vec3d> swept;
    for (const auto* v : *paintTouchedVertices)
    {
      const auto it = movedVertices.find(v);
      swept.push_back(it != movedVertices.end() ? it->second : v->position());
    }
    sweptTargetVerts = std::move(swept);
  }

  Brush candidate = origBrush;
  if (!oldToNew.empty())
  {
    auto res = candidate.sculptVertices(worldBounds, oldToNew, uvLock);
    if (
      !res.is_success() || candidate.vertexCount() != origBrush.vertexCount()
      || candidate.faceCount() < 4u || !worldBounds.contains(candidate.bounds()))
    {
      out.becameNonConvex = true;
      return out;
    }
  }

  if (paintMaterial || eraseMaterials)
  {
    candidate = *finalizeBrushMaterialPaint(
      std::move(candidate),
      paintTouchedVertices,
      strokeNormal,
      paintMaterial,
      eraseMaterials,
      sweptTargetVerts);
  }
  out.singleBrush = std::move(candidate);
  return out;
}

struct BrushSculptSession::Impl
{
  bool active = false;
  bool previewMode = false;
  uint64_t strokeId = 0u;
  size_t liveBrushLimit = 256u;
  SculptFrame startFrame;
  vm::vec3d startOrigin{0.0, 0.0, 0.0};
  vm::vec3d startSurfaceNormal{0.0, 0.0, 1.0};
  vm::vec3d planeMoveDir{0.0, 0.0, 1.0};
  double levelOffset = 0.0;
  double gridStep = 16.0;
  uint64_t seed = 1u;

  std::unique_ptr<Transaction> transaction;

  // Persistent across the whole drag: tracks per-owner vertex float state so
  // fractional falloff accumulates without cross-owner or sub-unit key collisions.
  std::unordered_map<const BrushNode*, std::vector<std::pair<vm::vec3d, vm::vec3d>>>
    brushFloatState;
  std::unordered_map<const PatchNode*, std::unordered_map<size_t, vm::vec3d>>
    patchFloatState;
  std::unordered_map<BrushNode*, std::vector<std::pair<vm::vec3d, vm::vec3d>>>
    previewAndPendingMoves;
  std::unordered_map<PatchNode*, std::vector<std::pair<size_t, vm::vec3d>>>
    previewAndPendingPatchMoves;
  std::unordered_set<BrushNode*> pendingNonConvex;
  std::unordered_set<const BrushNode*> blockedNonConvexBrushes;
  bool warnedNonConvex = false;
  std::vector<vm::vec3f> previewLines;
  std::unordered_map<BrushNode*, std::vector<std::optional<HotspotFittedFaceRecord>>>
    preStrokeHotspotFits;
};

BrushSculptSession::BrushSculptSession()
  : m_impl{std::make_unique<Impl>()}
{
}

BrushSculptSession::~BrushSculptSession() = default;
BrushSculptSession::BrushSculptSession(BrushSculptSession&&) noexcept = default;
BrushSculptSession& BrushSculptSession::operator=(BrushSculptSession&&) noexcept = default;

bool BrushSculptSession::active() const
{
  return m_impl && m_impl->active;
}

bool BrushSculptSession::previewMode() const
{
  return m_impl && m_impl->previewMode;
}

bool BrushSculptSession::hasPendingSplits() const
{
  return false;
}

size_t BrushSculptSession::blockedNonConvexCount() const
{
  return m_impl ? m_impl->blockedNonConvexBrushes.size() : 0u;
}

void BrushSculptSession::beginStroke(
  Map& map,
  const SculptFrame& startFrame,
  const SculptParams& params,
  const uint64_t strokeId,
  const size_t liveBrushLimit)
{
  m_impl->active = true;
  m_impl->previewMode = false;
  m_impl->strokeId = strokeId;
  m_impl->liveBrushLimit = std::max<size_t>(1u, liveBrushLimit);
  m_impl->startFrame = startFrame;
  m_impl->startOrigin = startFrame.center;
  m_impl->startSurfaceNormal = vm::is_zero(startFrame.normal, 1e-6)
                                 ? vm::vec3d{0.0, 0.0, 1.0}
                                 : vm::normalize(startFrame.normal);
  m_impl->planeMoveDir = sculptPlaneMoveAxis(m_impl->startSurfaceNormal, params.op);
  m_impl->gridStep = std::max(1e-3, Grid::actualSize(map.grid().size()));
  if (params.op == SculptOperation::Level && params.snapToGrid)
  {
    const double origProj = vm::dot(m_impl->startOrigin, m_impl->planeMoveDir);
    const double snappedProj = std::round(origProj / m_impl->gridStep) * m_impl->gridStep;
    m_impl->startOrigin =
      m_impl->startOrigin + m_impl->planeMoveDir * (snappedProj - origProj);
  }
  m_impl->levelOffset = vm::dot(m_impl->startOrigin, m_impl->planeMoveDir);
  m_impl->seed = params.randomSeed;
  m_impl->brushFloatState.clear();
  m_impl->patchFloatState.clear();
  m_impl->previewAndPendingMoves.clear();
  m_impl->previewAndPendingPatchMoves.clear();
  m_impl->pendingNonConvex.clear();
  m_impl->blockedNonConvexBrushes.clear();
  m_impl->warnedNonConvex = false;
  m_impl->previewLines.clear();
  m_impl->preStrokeHotspotFits.clear();
  m_impl->transaction = std::make_unique<Transaction>(
    map, params.op == SculptOperation::Paint
           ? "Paint Geometry"
           : (params.op == SculptOperation::Erase ? "Erase Paint" : "Sculpt Geometry"));
}

void BrushSculptSession::applyStep(
  Map& map,
  const vm::vec3d& cursorPos,
  const SculptParams& params,
  PrePaintMaterialMap& prePaintMaterials,
  PrePaintPatchMaterialMap* prePaintPatchMaterials)
{
  if (!m_impl->active)
  {
    return;
  }

  const double radius = std::max(1.0, params.size);
  const bool isPlaneOp =
    (params.op == SculptOperation::Level || params.op == SculptOperation::Ramp);
  const vm::vec3d& strokeDir =
    isPlaneOp ? m_impl->planeMoveDir : m_impl->startFrame.normal;
  const SculptFrame stepFrame =
    isPlaneOp ? makeSculptFrame(cursorPos, m_impl->planeMoveDir)
              : SculptFrame{
                  cursorPos,
                  m_impl->startFrame.normal,
                  m_impl->startFrame.tangent,
                  m_impl->startFrame.bitangent};

  const bool isPaintOnly = (params.op == SculptOperation::Paint);
  const bool isErase = (params.op == SculptOperation::Erase);
  const bool wantsPaint =
    (isPaintOnly || params.alsoPaint) && !params.paintMaterial.empty();

  auto recordPrePaintForBrush = [&](const BrushNode* bn) {
    if (prePaintMaterials.contains(bn))
    {
      return;
    }
    std::vector<std::pair<vm::vec3d, std::string>> mats;
    mats.reserve(bn->brush().faceCount());
    for (const auto& f : bn->brush().faces())
    {
      mats.emplace_back(f.center(), f.materialName());
    }
    prePaintMaterials.emplace(bn, std::move(mats));
  };

  auto recordPrePaintForPatch = [&](const PatchNode* pn) {
    if (prePaintPatchMaterials && !prePaintPatchMaterials->contains(pn))
    {
      prePaintPatchMaterials->emplace(pn, pn->patch().materialName());
    }
  };

  if (isPaintOnly || isErase)
  {
    const auto brushes = selectedBrushNodesForPaint(
      map.worldNode(), map.editorContext(), stepFrame, radius, params.shape);
    const auto patches = selectedPatchNodesForPaint(map, stepFrame, radius, params.shape);
    if (brushes.empty() && patches.empty())
    {
      return;
    }

    std::vector<std::pair<BrushNode*, Brush>> updated;
    std::vector<std::pair<PatchNode*, BezierPatch>> updatedPatches;
    std::vector<Node*> touchedNodes;
    updated.reserve(brushes.size());
    updatedPatches.reserve(patches.size());
    touchedNodes.reserve(brushes.size() + patches.size());

    for (auto* brushNode : brushes)
    {
      if (isPaintOnly)
      {
        if (params.paintMaterial.empty())
        {
          continue;
        }
        recordPrePaintForBrush(brushNode);
        Brush b = brushNode->brush();
        bool changed = false;
        for (size_t i = 0u; i < b.faceCount(); ++i)
        {
          auto& f = b.face(i);
          if (vm::dot(f.normal(), m_impl->startFrame.normal) <= FacePaintNormalDotMin)
          {
            continue;
          }
          bool touches = false;
          for (const auto* v : f.vertices())
          {
            const vm::vec3d rel = v->position() - cursorPos;
            const double u = vm::dot(rel, stepFrame.tangent) / radius;
            const double vCoord = vm::dot(rel, stepFrame.bitangent) / radius;
            if (sculptShapeNormalizedDistance(params.shape, u, vCoord) <= 1.0)
            {
              touches = true;
              break;
            }
          }
          if (touches && f.materialName() != params.paintMaterial)
          {
            f.setMaterialName(params.paintMaterial);
            changed = true;
          }
        }
        if (changed)
        {
          updated.emplace_back(brushNode, std::move(b));
          touchedNodes.push_back(brushNode);
        }
      }
      else // Erase
      {
        const auto preIt = prePaintMaterials.find(brushNode);
        if (preIt == prePaintMaterials.end())
        {
          continue;
        }
        Brush b = brushNode->brush();
        bool changed = false;
        for (size_t i = 0u; i < b.faceCount(); ++i)
        {
          auto& f = b.face(i);
          if (vm::dot(f.normal(), m_impl->startFrame.normal) <= FacePaintNormalDotMin)
          {
            continue;
          }
          bool touches = false;
          for (const auto* v : f.vertices())
          {
            const vm::vec3d rel = v->position() - cursorPos;
            const double u = vm::dot(rel, stepFrame.tangent) / radius;
            const double vCoord = vm::dot(rel, stepFrame.bitangent) / radius;
            if (sculptShapeNormalizedDistance(params.shape, u, vCoord) <= 1.0)
            {
              touches = true;
              break;
            }
          }
          if (!touches)
          {
            continue;
          }
          const auto center = f.center();
          std::string origMat;
          double bestDist = std::numeric_limits<double>::max();
          for (const auto& [oldC, mat] : preIt->second)
          {
            const double d = vm::distance(center, oldC);
            if (d < bestDist)
            {
              bestDist = d;
              origMat = mat;
            }
          }
          if (!origMat.empty() && f.materialName() != origMat)
          {
            f.setMaterialName(origMat);
            changed = true;
          }
        }
        if (changed)
        {
          updated.emplace_back(brushNode, std::move(b));
          touchedNodes.push_back(brushNode);
        }
      }
    }

    for (auto* patchNode : patches)
    {
      if (isPaintOnly)
      {
        if (params.paintMaterial.empty())
        {
          continue;
        }
        recordPrePaintForPatch(patchNode);
        if (patchNode->patch().materialName() != params.paintMaterial)
        {
          BezierPatch p = patchNode->patch();
          p.setMaterialName(params.paintMaterial);
          updatedPatches.emplace_back(patchNode, std::move(p));
          touchedNodes.push_back(patchNode);
        }
      }
      else if (prePaintPatchMaterials)
      {
        if (const auto it = prePaintPatchMaterials->find(patchNode);
            it != prePaintPatchMaterials->end()
            && patchNode->patch().materialName() != it->second)
        {
          BezierPatch p = patchNode->patch();
          p.setMaterialName(it->second);
          updatedPatches.emplace_back(patchNode, std::move(p));
          touchedNodes.push_back(patchNode);
        }
      }
    }

    if (!updated.empty() || !updatedPatches.empty())
    {
      applyGeometryStrokeStep(
        map,
        isPaintOnly ? "Paint Geometry" : "Erase Paint",
        m_impl->strokeId,
        std::move(updated),
        std::move(updatedPatches),
        collectContainingGroups(touchedNodes));
    }
    return;
  }

  // Sculpt operations: Raise, Lower, Level, Ramp, Smooth, Roughen
  const double lateralHalf = radius + m_impl->gridStep * 2.0;
  vm::vec3d halfExtents = vm::vec3d::fill(lateralHalf);
  if (isPlaneOp)
  {
    const double axisHalf = std::max(lateralHalf * 4.0, 2048.0);
    halfExtents = vm::vec3d{
      std::abs(m_impl->planeMoveDir.x()) > 0.5 ? axisHalf : lateralHalf,
      std::abs(m_impl->planeMoveDir.y()) > 0.5 ? axisHalf : lateralHalf,
      std::abs(m_impl->planeMoveDir.z()) > 0.5 ? axisHalf : lateralHalf};
  }
  const auto queryBounds =
    vm::bbox3d{cursorPos - halfExtents, cursorPos + halfExtents};

  std::vector<vm::vec3d> clusterPositions;
  std::vector<std::vector<BrushNode*>> clusterBrushes;
  std::vector<bool> clusterShared;
  std::vector<bool> clusterFacesStrokeNormal;
  std::unordered_map<BrushNode*, std::vector<std::pair<const BrushVertex*, size_t>>>
    brushVertToCluster;

  std::unordered_map<PatchNode*, std::vector<PatchCtrlRef>> patchCtrlToCluster;
  std::vector<std::vector<size_t>> clusterNeighbors;

  collectSelectedBrushVertexClusters(
    map.worldNode(),
    map.editorContext(),
    queryBounds,
    strokeDir,
    clusterPositions,
    clusterBrushes,
    clusterShared,
    clusterFacesStrokeNormal,
    brushVertToCluster);

  clusterNeighbors.resize(clusterPositions.size());

  // Compute neighbor clusters for Smooth via edges of touched selected brushes
  if (params.op == SculptOperation::Smooth && !brushVertToCluster.empty())
  {
    for (const auto& [bn, vertPairs] : brushVertToCluster)
    {
      std::unordered_map<const BrushVertex*, size_t> vToC;
      for (const auto& [vPtr, cIdx] : vertPairs)
      {
        vToC.emplace(vPtr, cIdx);
      }
      for (const auto* edge : bn->brush().edges())
      {
        const auto i0 = vToC.find(edge->firstVertex());
        const auto i1 = vToC.find(edge->secondVertex());
        if (
          i0 != vToC.end() && i1 != vToC.end() && i0->second != i1->second
          && clusterFacesStrokeNormal[i0->second]
          && clusterFacesStrokeNormal[i1->second])
        {
          clusterNeighbors[i0->second].push_back(i1->second);
          clusterNeighbors[i1->second].push_back(i0->second);
        }
      }
    }
  }

  collectSelectedPatchClusters(
    map,
    queryBounds,
    strokeDir,
    clusterPositions,
    clusterShared,
    clusterFacesStrokeNormal,
    clusterNeighbors,
    patchCtrlToCluster);

  if (clusterPositions.empty())
  {
    return;
  }

  if (
    !m_impl->previewMode
    && (brushVertToCluster.size() + patchCtrlToCluster.size()) > m_impl->liveBrushLimit)
  {
    m_impl->previewMode = true;
  }

  std::unordered_map<size_t, vm::vec3d> movedClusterGridPos;
  std::unordered_map<size_t, vm::vec3d> pendingFloatPos;
  const vm::vec3d& n = m_impl->startFrame.normal;
  m_impl->gridStep = std::max(1e-3, Grid::actualSize(map.grid().size()));
  const double gridStep = m_impl->gridStep;

  auto lookupClusterFloatPos = [&](const size_t cIdx, const vm::vec3d& curPos) {
    if (cIdx < clusterBrushes.size())
    {
      for (const BrushNode* bn : clusterBrushes[cIdx])
      {
        if (const auto bIt = m_impl->brushFloatState.find(bn);
            bIt != m_impl->brushFloatState.end())
        {
          for (const auto& [trackedPos, fPos] : bIt->second)
          {
            if (vm::distance(trackedPos, curPos) <= VertexEpsilon)
            {
              return fPos;
            }
          }
        }
      }
    }
    for (const auto& [pn, refs] : patchCtrlToCluster)
    {
      const auto pIt = m_impl->patchFloatState.find(pn);
      if (pIt == m_impl->patchFloatState.end())
      {
        continue;
      }
      const size_t pCols = pn->patch().pointColumnCount();
      for (const auto& ref : refs)
      {
        if (ref.clusterIdx == cIdx)
        {
          if (const auto cpIt = pIt->second.find(ref.row * pCols + ref.col);
              cpIt != pIt->second.end())
          {
            return cpIt->second;
          }
        }
      }
    }
    return curPos;
  };

  for (size_t cIdx = 0u; cIdx < clusterPositions.size(); ++cIdx)
  {
    if (clusterShared[cIdx] || !clusterFacesStrokeNormal[cIdx])
    {
      continue;
    }

    const vm::vec3d& pos = clusterPositions[cIdx];
    const vm::vec3d rel = pos - cursorPos;
    const double u = vm::dot(rel, stepFrame.tangent) / radius;
    const double vCoord = vm::dot(rel, stepFrame.bitangent) / radius;
    const double dist = sculptShapeNormalizedDistance(params.shape, u, vCoord);
    if (dist > 1.0)
    {
      continue;
    }

    const double falloff =
      isPlaneOp ? sculptPlaneFalloff(dist) : sculptFalloff(dist, params.size);
    if (falloff <= 0.0)
    {
      continue;
    }

    vm::vec3d floatPos = lookupClusterFloatPos(cIdx, pos);

    const double amount = std::max(1.0, params.intensity);
    const double moveStep = params.snapToGrid ? std::max(gridStep, amount) : amount;
    const double planeStrength = std::clamp(amount / 16.0, 0.05, 1.0);
    vm::vec3d delta{0.0, 0.0, 0.0};

    switch (params.op)
    {
    case SculptOperation::Raise:
      delta = n * (moveStep * falloff);
      break;
    case SculptOperation::Lower:
      delta = -n * (moveStep * falloff);
      break;
    case SculptOperation::Level: {
      const double diff = vm::dot(m_impl->startOrigin - floatPos, m_impl->planeMoveDir);
      delta = m_impl->planeMoveDir * (diff * falloff * planeStrength);
      break;
    }
    case SculptOperation::Ramp: {
      const double denom = vm::dot(m_impl->startSurfaceNormal, m_impl->planeMoveDir);
      if (std::abs(denom) > 1e-6)
      {
        const double t =
          -vm::dot(m_impl->startSurfaceNormal, floatPos - m_impl->startOrigin) / denom;
        const vm::vec3d targetOnPlane = floatPos + m_impl->planeMoveDir * t;
        const vm::bbox3d safeBounds = map.worldBounds().expand(-16.0);
        const vm::vec3d clampedTarget =
          vm::clamp(targetOnPlane, safeBounds.min, safeBounds.max);
        const double clampedDiff =
          vm::dot(clampedTarget - floatPos, m_impl->planeMoveDir);
        delta = m_impl->planeMoveDir * (clampedDiff * falloff * planeStrength);
      }
      break;
    }
    case SculptOperation::Smooth: {
      const auto& nbrs = clusterNeighbors[cIdx];
      if (!nbrs.empty())
      {
        vm::vec3d sum{0.0, 0.0, 0.0};
        for (const size_t ni : nbrs)
        {
          sum = sum + clusterPositions[ni];
        }
        const vm::vec3d mean = sum / static_cast<double>(nbrs.size());
        const double diff = vm::dot(mean - floatPos, n);
        const double weight = std::clamp(falloff * std::min(1.0, amount / 16.0), 0.1, 1.0);
        delta = n * (diff * weight);
      }
      break;
    }
    case SculptOperation::Roughen: {
      const double rSigned = deterministicNoiseSigned(pos, m_impl->seed++);
      const double roughenStep = params.snapToGrid ? std::max(gridStep, amount) : amount;
      delta = n * (rSigned * roughenStep * falloff);
      break;
    }
    case SculptOperation::Paint:
    case SculptOperation::Erase:
      break;
    }

    floatPos = floatPos + delta;
    pendingFloatPos.emplace(cIdx, floatPos);

    const vm::vec3d targetPos =
      params.snapToGrid ? roundPointToGrid(floatPos, gridStep) : floatPos;
    if (vm::distance(targetPos, pos) > 1e-4)
    {
      movedClusterGridPos.emplace(cIdx, targetPos);
    }
  }

  if (movedClusterGridPos.empty())
  {
    return;
  }

  auto saveFloatStateForCluster = [&](const size_t cIdx, const vm::vec3d& keyPos, const vm::vec3d& fltPos) {
    if (cIdx < clusterBrushes.size())
    {
      for (const BrushNode* bn : clusterBrushes[cIdx])
      {
        auto& vec = m_impl->brushFloatState[bn];
        const vm::vec3d oldCurPos = clusterPositions[cIdx];
        bool updated = false;
        for (auto& entry : vec)
        {
          if (vm::distance(entry.first, oldCurPos) <= VertexEpsilon)
          {
            entry.first = keyPos;
            entry.second = fltPos;
            updated = true;
            break;
          }
        }
        if (!updated)
        {
          vec.emplace_back(keyPos, fltPos);
        }
      }
    }
    for (const auto& [pn, refs] : patchCtrlToCluster)
    {
      const size_t pCols = pn->patch().pointColumnCount();
      auto& pMap = m_impl->patchFloatState[pn];
      for (const auto& ref : refs)
      {
        if (ref.clusterIdx == cIdx)
        {
          pMap[ref.row * pCols + ref.col] = fltPos;
        }
      }
    }
  };

  if (m_impl->previewMode)
  {
    for (const auto& [cIdx, targetPos] : movedClusterGridPos)
    {
      const auto fIt = pendingFloatPos.find(cIdx);
      saveFloatStateForCluster(
        cIdx, clusterPositions[cIdx], fIt != pendingFloatPos.end() ? fIt->second : targetPos);
    }
    m_impl->previewLines.clear();
    for (const auto& [brushNode, vertPairs] : brushVertToCluster)
    {
      std::unordered_map<const BrushVertex*, vm::vec3d> movedMap;
      for (const auto& [vPtr, cIdx] : vertPairs)
      {
        if (const auto it = movedClusterGridPos.find(cIdx); it != movedClusterGridPos.end())
        {
          movedMap.emplace(vPtr, it->second);
        }
      }
      if (movedMap.empty())
      {
        continue;
      }
      if (
        map.editorContext().hotspotKeepFitted()
        && !m_impl->preStrokeHotspotFits.contains(brushNode))
      {
        auto fits = captureBrushHotspotFits(map, brushNode->brush());
        if (hasAnyCapturedHotspotFits(fits))
        {
          m_impl->preStrokeHotspotFits.emplace(brushNode, std::move(fits));
        }
      }
      if (wantsPaint)
      {
        recordPrePaintForBrush(brushNode);
      }

      auto& savedPairs = m_impl->previewAndPendingMoves[brushNode];
      for (const auto& [vp, np] : movedMap)
      {
        const vm::vec3d origPos = vp->position();
        bool replaced = false;
        for (auto& [ep, enp] : savedPairs)
        {
          if (vm::distance(ep, origPos) <= VertexEpsilon)
          {
            enp = np;
            replaced = true;
            break;
          }
        }
        if (!replaced)
        {
          savedPairs.emplace_back(origPos, np);
        }
      }
      for (const auto* edge : brushNode->brush().edges())
      {
        const auto posOf = [&](const BrushVertex* v) {
          const vm::vec3d& vp = v->position();
          for (const auto& [ep, np] : savedPairs)
          {
            if (vm::distance(ep, vp) <= VertexEpsilon)
            {
              return vm::vec3f{np};
            }
          }
          return vm::vec3f{vp};
        };
        m_impl->previewLines.push_back(posOf(edge->firstVertex()));
        m_impl->previewLines.push_back(posOf(edge->secondVertex()));
      }
    }

    for (const auto& [patchNode, refs] : patchCtrlToCluster)
    {
      bool anyMoved = false;
      auto& savedPatchMoves = m_impl->previewAndPendingPatchMoves[patchNode];
      const size_t cols = patchNode->patch().pointColumnCount();
      const size_t rows = patchNode->patch().pointRowCount();
      for (const auto& ref : refs)
      {
        if (const auto it = movedClusterGridPos.find(ref.clusterIdx);
            it != movedClusterGridPos.end())
        {
          anyMoved = true;
          const size_t flatIdx = ref.row * cols + ref.col;
          bool updatedExisting = false;
          for (auto& [eIdx, ePos] : savedPatchMoves)
          {
            if (eIdx == flatIdx)
            {
              ePos = it->second;
              updatedExisting = true;
              break;
            }
          }
          if (!updatedExisting)
          {
            savedPatchMoves.emplace_back(flatIdx, it->second);
          }
        }
      }
      if (!anyMoved)
      {
        continue;
      }
      if (wantsPaint)
      {
        recordPrePaintForPatch(patchNode);
      }
      auto ctrlPos = [&](const size_t r, const size_t c) {
        const size_t flatIdx = r * cols + c;
        for (const auto& [eIdx, ePos] : savedPatchMoves)
        {
          if (eIdx == flatIdx)
          {
            return vm::vec3f{ePos};
          }
        }
        return vm::vec3f{patchNode->patch().controlPoint(r, c).xyz()};
      };
      for (size_t r = 0u; r < rows; ++r)
      {
        for (size_t c = 0u; c < cols; ++c)
        {
          if (c + 1u < cols)
          {
            m_impl->previewLines.push_back(ctrlPos(r, c));
            m_impl->previewLines.push_back(ctrlPos(r, c + 1u));
          }
          if (r + 1u < rows)
          {
            m_impl->previewLines.push_back(ctrlPos(r, c));
            m_impl->previewLines.push_back(ctrlPos(r + 1u, c));
          }
        }
      }
    }
    return;
  }

  std::vector<std::pair<BrushNode*, Brush>> liveUpdates;
  std::vector<std::pair<PatchNode*, BezierPatch>> livePatchUpdates;
  std::vector<Node*> touchedNodes;

  // Watertight non-convex guard: applies ONLY to brushes; patches have full vertex freedom.
  const size_t maxConvergencePasses = brushVertToCluster.size() + 1u;
  for (size_t pass = 0u; pass < maxConvergencePasses && !brushVertToCluster.empty(); ++pass)
  {
    liveUpdates.clear();
    touchedNodes.clear();
    std::vector<BrushNode*> newlyBlocked;

    for (const auto& [brushNode, vertPairs] : brushVertToCluster)
    {
      std::unordered_map<const BrushVertex*, vm::vec3d> movedMap;
      std::unordered_set<const BrushVertex*> touchedVerts;
      for (const auto& [vPtr, cIdx] : vertPairs)
      {
        if (const auto it = movedClusterGridPos.find(cIdx);
            it != movedClusterGridPos.end())
        {
          movedMap.emplace(vPtr, it->second);
          touchedVerts.insert(vPtr);
        }
      }
      if (movedMap.empty())
      {
        continue;
      }
      if (
        map.editorContext().hotspotKeepFitted()
        && !m_impl->preStrokeHotspotFits.contains(brushNode))
      {
        auto fits = captureBrushHotspotFits(map, brushNode->brush());
        if (hasAnyCapturedHotspotFits(fits))
        {
          m_impl->preStrokeHotspotFits.emplace(brushNode, std::move(fits));
        }
      }

      const auto res = rebuildOrSplitSculptedBrush(
        brushNode->brush(),
        movedMap,
        map.worldNode().mapFormat(),
        map.worldBounds(),
        map.editorContext().uvLock(),
        strokeDir,
        wantsPaint ? std::optional<std::string>{params.paintMaterial} : std::nullopt,
        nullptr,
        &touchedVerts);

      if (!res.becameNonConvex && res.singleBrush)
      {
        liveUpdates.emplace_back(brushNode, *res.singleBrush);
        touchedNodes.push_back(brushNode);
      }
      else
      {
        newlyBlocked.push_back(brushNode);
      }
    }

    if (newlyBlocked.empty())
    {
      break;
    }

    bool erasedAny = false;
    for (auto* blockedNode : newlyBlocked)
    {
      m_impl->blockedNonConvexBrushes.insert(blockedNode);
      if (const auto vpIt = brushVertToCluster.find(blockedNode);
          vpIt != brushVertToCluster.end())
      {
        for (const auto& [vPtr, cIdx] : vpIt->second)
        {
          if (movedClusterGridPos.erase(cIdx) > 0u)
          {
            erasedAny = true;
          }
          pendingFloatPos.erase(cIdx);
        }
      }
    }
    if (!erasedAny || movedClusterGridPos.empty())
    {
      liveUpdates.clear();
      touchedNodes.clear();
      break;
    }
  }

  for (const auto& [cIdx, targetPos] : movedClusterGridPos)
  {
    const auto fIt = pendingFloatPos.find(cIdx);
    saveFloatStateForCluster(
      cIdx, targetPos, fIt != pendingFloatPos.end() ? fIt->second : targetPos);
  }

  const vm::bbox3d safePatchBounds = map.worldBounds().expand(-1.0);
  for (const auto& [patchNode, refs] : patchCtrlToCluster)
  {
    BezierPatch p = patchNode->patch();
    bool changed = false;
    for (const auto& ref : refs)
    {
      if (const auto it = movedClusterGridPos.find(ref.clusterIdx);
          it != movedClusterGridPos.end())
      {
        const vm::vec3d dst = vm::clamp(it->second, safePatchBounds.min, safePatchBounds.max);
        if (std::isfinite(dst.x()) && std::isfinite(dst.y()) && std::isfinite(dst.z()))
        {
          const auto& oldPt = p.controlPoint(ref.row, ref.col);
          p.setControlPoint(
            ref.row,
            ref.col,
            BezierPatch::Point{dst.x(), dst.y(), dst.z(), oldPt[3], oldPt[4]});
          changed = true;
        }
      }
    }
    if (wantsPaint && changed && p.materialName() != params.paintMaterial)
    {
      recordPrePaintForPatch(patchNode);
      p.setMaterialName(params.paintMaterial);
    }
    if (changed)
    {
      livePatchUpdates.emplace_back(patchNode, std::move(p));
      touchedNodes.push_back(patchNode);
    }
  }

  if (wantsPaint)
  {
    for (const auto& [brushNode, _] : liveUpdates)
    {
      recordPrePaintForBrush(brushNode);
    }
  }

  if (!m_impl->blockedNonConvexBrushes.empty() && !m_impl->warnedNonConvex)
  {
    m_impl->warnedNonConvex = true;
    map.logger().warn() << "Sculpting skipped " << m_impl->blockedNonConvexBrushes.size()
                        << " brush(es) to prevent non-convex or invalid brush geometry.";
  }

  if (!liveUpdates.empty() || !livePatchUpdates.empty())
  {
    applyGeometryStrokeStep(
      map,
      "Sculpt Geometry",
      m_impl->strokeId,
      std::move(liveUpdates),
      std::move(livePatchUpdates),
      collectContainingGroups(touchedNodes));
  }
}

bool BrushSculptSession::endStroke(
  Map& map,
  const SculptParams& params,
  PrePaintMaterialMap& prePaintMaterials,
  PrePaintPatchMaterialMap* prePaintPatchMaterials)
{
  if (!m_impl->active)
  {
    return false;
  }

  const bool isPlaneOp =
    (params.op == SculptOperation::Level || params.op == SculptOperation::Ramp);
  const vm::vec3d& strokeDir =
    isPlaneOp ? m_impl->planeMoveDir : m_impl->startFrame.normal;
  const bool wantsPaint = params.alsoPaint && !params.paintMaterial.empty();
  std::vector<std::pair<BrushNode*, Brush>> finalSingleUpdates;
  std::vector<std::pair<PatchNode*, BezierPatch>> finalPatchUpdates;
  std::vector<Node*> singleTouchedNodes;

  if (m_impl->previewMode)
  {
    std::vector<vm::vec3d> previewClusterOrigins;
    std::unordered_map<LocalCell, std::vector<size_t>, LocalCellHash> previewBuckets;
    auto clusterForOrigin = [&](const vm::vec3d& pt) {
      const auto cMin = cellForPoint(pt - vm::vec3d::fill(VertexEpsilon * 2.0));
      const auto cMax = cellForPoint(pt + vm::vec3d::fill(VertexEpsilon * 2.0));
      for (int64_t cx = cMin.x; cx <= cMax.x; ++cx)
      {
        for (int64_t cy = cMin.y; cy <= cMax.y; ++cy)
        {
          for (int64_t cz = cMin.z; cz <= cMax.z; ++cz)
          {
            if (const auto bIt = previewBuckets.find(LocalCell{cx, cy, cz});
                bIt != previewBuckets.end())
            {
              for (const size_t idx : bIt->second)
              {
                if (vm::distance(previewClusterOrigins[idx], pt) <= VertexEpsilon)
                {
                  return idx;
                }
              }
            }
          }
        }
      }
      const size_t idx = previewClusterOrigins.size();
      previewClusterOrigins.push_back(pt);
      previewBuckets[cellForPoint(pt)].push_back(idx);
      return idx;
    };

    struct PreviewBrushVertBinding
    {
      const BrushVertex* vertex;
      size_t clusterIdx;
      vm::vec3d targetPos;
    };
    std::unordered_map<BrushNode*, std::vector<PreviewBrushVertBinding>> previewBindings;
    for (const auto& [brushNode, pairs] : m_impl->previewAndPendingMoves)
    {
      auto& vec = previewBindings[brushNode];
      for (const auto* liveVert : brushNode->brush().vertices())
      {
        for (const auto& [ep, np] : pairs)
        {
          if (vm::distance(liveVert->position(), ep) <= VertexEpsilon)
          {
            vec.push_back(
              PreviewBrushVertBinding{liveVert, clusterForOrigin(ep), np});
            break;
          }
        }
      }
    }

    std::unordered_set<size_t> cancelledPreviewClusters;
    const size_t maxPreviewPasses = previewBindings.size() + 1u;
    for (size_t pass = 0u; pass < maxPreviewPasses && !previewBindings.empty(); ++pass)
    {
      finalSingleUpdates.clear();
      singleTouchedNodes.clear();
      std::vector<BrushNode*> newlyBlocked;

      for (const auto& [brushNode, bindings] : previewBindings)
      {
        std::unordered_map<const BrushVertex*, vm::vec3d> movedMap;
        std::unordered_set<const BrushVertex*> touchedVerts;
        for (const auto& b : bindings)
        {
          if (!cancelledPreviewClusters.contains(b.clusterIdx))
          {
            movedMap.emplace(b.vertex, b.targetPos);
            touchedVerts.insert(b.vertex);
          }
        }
        if (movedMap.empty())
        {
          continue;
        }

        if (wantsPaint && !prePaintMaterials.contains(brushNode))
        {
          std::vector<std::pair<vm::vec3d, std::string>> mats;
          for (const auto& f : brushNode->brush().faces())
          {
            mats.emplace_back(f.center(), f.materialName());
          }
          prePaintMaterials.emplace(brushNode, std::move(mats));
        }

        auto res = rebuildOrSplitSculptedBrush(
          brushNode->brush(),
          movedMap,
          map.worldNode().mapFormat(),
          map.worldBounds(),
          map.editorContext().uvLock(),
          strokeDir,
          wantsPaint ? std::optional<std::string>{params.paintMaterial} : std::nullopt,
          nullptr,
          &touchedVerts);

        if (!res.becameNonConvex && res.singleBrush)
        {
          finalSingleUpdates.emplace_back(brushNode, std::move(*res.singleBrush));
          singleTouchedNodes.push_back(brushNode);
        }
        else
        {
          newlyBlocked.push_back(brushNode);
        }
      }

      if (newlyBlocked.empty())
      {
        break;
      }

      bool erasedAny = false;
      for (auto* blockedNode : newlyBlocked)
      {
        m_impl->blockedNonConvexBrushes.insert(blockedNode);
        for (const auto& b : previewBindings[blockedNode])
        {
          if (cancelledPreviewClusters.insert(b.clusterIdx).second)
          {
            erasedAny = true;
          }
        }
      }
      if (!erasedAny)
      {
        finalSingleUpdates.clear();
        singleTouchedNodes.clear();
        break;
      }
    }

    const vm::bbox3d safePatchBounds = map.worldBounds().expand(-1.0);
    for (const auto& [patchNode, patchMoves] : m_impl->previewAndPendingPatchMoves)
    {
      BezierPatch p = patchNode->patch();
      const size_t cols = p.pointColumnCount();
      const size_t rows = p.pointRowCount();
      bool changed = false;
      for (const auto& [flatIdx, np] : patchMoves)
      {
        const size_t r = flatIdx / cols;
        const size_t c = flatIdx % cols;
        if (r < rows && c < cols && std::isfinite(np.x()) && std::isfinite(np.y())
            && std::isfinite(np.z()))
        {
          const auto& oldPt = p.controlPoint(r, c);
          if (cancelledPreviewClusters.contains(clusterForOrigin(oldPt.xyz())))
          {
            continue;
          }
          const vm::vec3d dst = vm::clamp(np, safePatchBounds.min, safePatchBounds.max);
          p.setControlPoint(
            r, c, BezierPatch::Point{dst.x(), dst.y(), dst.z(), oldPt[3], oldPt[4]});
          changed = true;
        }
      }
      if (wantsPaint && changed && p.materialName() != params.paintMaterial)
      {
        if (prePaintPatchMaterials && !prePaintPatchMaterials->contains(patchNode))
        {
          prePaintPatchMaterials->emplace(patchNode, patchNode->patch().materialName());
        }
        p.setMaterialName(params.paintMaterial);
      }
      if (changed)
      {
        finalPatchUpdates.emplace_back(patchNode, std::move(p));
        singleTouchedNodes.push_back(patchNode);
      }
    }
  }

  if (!m_impl->blockedNonConvexBrushes.empty() && !m_impl->warnedNonConvex)
  {
    m_impl->warnedNonConvex = true;
    map.logger().warn() << "Sculpting skipped " << m_impl->blockedNonConvexBrushes.size()
                        << " brush(es) to prevent non-convex or invalid brush geometry.";
  }

  if (!finalSingleUpdates.empty() || !finalPatchUpdates.empty())
  {
    applyGeometryStrokeStep(
      map,
      "Sculpt Geometry",
      m_impl->strokeId,
      std::move(finalSingleUpdates),
      std::move(finalPatchUpdates),
      collectContainingGroups(singleTouchedNodes));
  }

  bool ok = true;
  if (m_impl->transaction)
  {
    if (map.editorContext().hotspotKeepFitted() && !m_impl->preStrokeHotspotFits.empty())
    {
      auto refitNodes = std::vector<std::pair<Node*, NodeContents>>{};
      auto refitTouched = std::vector<Node*>{};
      for (const auto& [brushNode, beforeFits] : m_impl->preStrokeHotspotFits)
      {
        if (!brushNode || !brushNode->parent() || !hasAnyCapturedHotspotFits(beforeFits))
        {
          continue;
        }
        auto newBrush = brushNode->brush();
        refitBrushHotspotFits(map, newBrush, beforeFits, true, false);
        if (newBrush != brushNode->brush())
        {
          refitNodes.emplace_back(brushNode, NodeContents{std::move(newBrush)});
          refitTouched.push_back(brushNode);
        }
      }
      if (!refitNodes.empty())
      {
        updateNodeContents(
          map,
          "Refit Hotspot Faces",
          std::move(refitNodes),
          collectContainingGroups(refitTouched));
      }
    }
    ok = m_impl->transaction->commit();
    m_impl->transaction.reset();
  }
  m_impl->active = false;
  m_impl->previewMode = false;
  m_impl->brushFloatState.clear();
  m_impl->patchFloatState.clear();
  m_impl->previewAndPendingMoves.clear();
  m_impl->previewAndPendingPatchMoves.clear();
  m_impl->pendingNonConvex.clear();
  m_impl->previewLines.clear();
  m_impl->preStrokeHotspotFits.clear();
  return ok;
}

void BrushSculptSession::cancelStroke(Map& /*map*/)
{
  if (!m_impl->active)
  {
    return;
  }
  if (m_impl->transaction)
  {
    m_impl->transaction->cancel();
    m_impl->transaction.reset();
  }
  m_impl->active = false;
  m_impl->previewMode = false;
  m_impl->brushFloatState.clear();
  m_impl->patchFloatState.clear();
  m_impl->previewAndPendingMoves.clear();
  m_impl->previewAndPendingPatchMoves.clear();
  m_impl->pendingNonConvex.clear();
  m_impl->blockedNonConvexBrushes.clear();
  m_impl->warnedNonConvex = false;
  m_impl->previewLines.clear();
  m_impl->preStrokeHotspotFits.clear();
}

std::vector<vm::vec3f> BrushSculptSession::previewEdgeLines() const
{
  return m_impl ? m_impl->previewLines : std::vector<vm::vec3f>{};
}

} // namespace tb::mdl

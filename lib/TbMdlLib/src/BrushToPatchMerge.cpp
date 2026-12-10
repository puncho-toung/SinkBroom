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

#include "mdl/BrushToPatchMerge.h"

#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"

#include "vm/bbox.h"
#include "vm/plane.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tb::mdl
{
namespace
{

/*
 * The conversion runs in four stages:
 *
 * 1. Outer surface extraction: every brush face is clipped against every other brush,
 *    discarding the parts that are buried inside another brush or that touch another
 *    brush's face back to back. Of two coplanar faces with the same orientation, only the
 *    one of the brush with the lower index survives.
 * 2. Coplanar merging: polygons in the same plane with the same material are merged
 *    pairwise across shared edges as long as the result stays convex, and collinear
 *    vertices (such as those left behind by a removed seam) are pruned.
 * 3. Tiling: the vertices of all polygons are welded so that shared corners have
 *    identical positions, pairs of triangles that form a smooth convex quad (as
 *    triangulated terrain does) are recombined, and every polygon is cut into quad tiles.
 *    A triangle becomes a degenerate tile with its apex collapsed on one side.
 * 4. Welding: tiles that share edges are assembled into maximal rectangular grids, and
 *    every grid becomes one patch.
 *
 * All polygons are kept in the reverse order of BrushFace::vertexPositions(), that is,
 * clockwise when viewed from outside the brush. This is the order that createPatch (see
 * PatchUtils.cpp) passes to makePatch, so a tile's corners c0, c1, c2 and c3 map directly
 * to the control points (0, 0), (0, 2), (2, 2) and (2, 0) of a 3x3 patch whose outward
 * normal is cross(c3 - c0, c1 - c0). Since the order is clockwise about the outward
 * normal, it is counter-clockwise about the inverted normal, which is therefore the
 * normal used for all winding (convexity, signed area) tests below.
 */

constexpr auto ClipEpsilon = 1e-2;
constexpr auto MinPolygonArea = 1e-2;
constexpr auto MinPolygonThickness = 1e-2;
constexpr auto CoplanarNormalEpsilon = 1e-5;
constexpr auto PlaneDistanceEpsilon = 1e-2;
constexpr auto GroupNormalEpsilon = 1e-4;
constexpr auto VertexEpsilon = 1e-2;
constexpr auto CollinearEpsilon = 1e-3;
constexpr auto ConvexEpsilon = 1e-4;
constexpr auto WeldEpsilon = 1e-2;
constexpr auto TerrainMinDot = 0.85;
constexpr auto TerrainMaxValence = size_t{5};
constexpr auto UvContinuityEpsilon = 1e-2;
constexpr auto UvAverageDistance = 0.5;
constexpr auto NearIntSnapEpsilon = 1e-3;

using Polygon = std::vector<vm::vec3d>;

struct OuterPolygon
{
  Polygon vertices;
  // the plane of the source face, with an outward normal
  vm::plane3d plane;
  std::string materialName;
  const BrushFace* sourceFace;
};

// The sum of the cross products of consecutive vertices: its direction is the normal
// about which the polygon is counter-clockwise, and its length is twice its area.
vm::vec3d areaVector(const Polygon& polygon)
{
  auto result = vm::vec3d{};
  for (size_t i = 0; i < polygon.size(); ++i)
  {
    result = result + vm::cross(polygon[i], polygon[(i + 1) % polygon.size()]);
  }
  return result;
}

double polygonArea(const Polygon& polygon)
{
  return 0.5 * vm::length(areaVector(polygon));
}

vm::bbox3d polygonBounds(const Polygon& polygon)
{
  return vm::bbox3d::merge_all(polygon.begin(), polygon.end());
}

vm::vec2d uvAt(const BrushFace& face, const vm::vec3d& position)
{
  return vm::vec2d{face.uvCoords(position)};
}

vm::vec3d snapNearInteger(const vm::vec3d& p)
{
  const auto snap = [](const double v) {
    const double r = std::round(v);
    return std::abs(v - r) < NearIntSnapEpsilon ? r : v;
  };
  return vm::vec3d{snap(p.x()), snap(p.y()), snap(p.z())};
}

bool isValidPiece(const Polygon& polygon)
{
  if (polygon.size() < 3)
  {
    return false;
  }
  const double area = polygonArea(polygon);
  if (area <= MinPolygonArea)
  {
    return false;
  }
  double maxEdgeLen = 0.0;
  for (size_t i = 0; i < polygon.size(); ++i)
  {
    maxEdgeLen =
      std::max(maxEdgeLen, vm::length(polygon[(i + 1) % polygon.size()] - polygon[i]));
  }
  return maxEdgeLen > VertexEpsilon && (2.0 * area / maxEdgeLen) >= MinPolygonThickness;
}

bool approxEqual(const vm::vec3d& lhs, const vm::vec3d& rhs)
{
  return vm::length(lhs - rhs) < VertexEpsilon;
}

// The inverted normal: the polygons are counter-clockwise about it, see above.
vm::vec3d windingNormal(const OuterPolygon& polygon)
{
  return -polygon.plane.normal;
}

/*
 * Stage 1: outer surface extraction
 */

struct SplitPolygon
{
  // the part above the plane, that is, strictly outside the brush the plane belongs to
  Polygon outsideFront;
  // the part below or on the plane
  Polygon insideBack;
};

/*
 * Splits a convex polygon by the given plane. A vertex further than eps above the plane is
 * outside, every other vertex is inside or on the plane. Vertices within eps of the plane
 * belong to both parts, and the edges that cross from one side to the other are cut at
 * the plane itself. A polygon without any vertex outside lies entirely in the back part,
 * and a polygon without any vertex more than eps below the plane lies entirely in the
 * front part.
 */
SplitPolygon splitPolygonByPlane(
  const Polygon& polygon, const vm::plane3d& plane, const double eps = ClipEpsilon)
{
  const auto n = polygon.size();

  auto distances = std::vector<double>{};
  distances.reserve(n);
  auto anyFront = false;
  auto anyBack = false;
  for (const auto& vertex : polygon)
  {
    const auto distance = plane.point_distance(vertex);
    anyFront = anyFront || distance > eps;
    anyBack = anyBack || distance < -eps;
    distances.push_back(distance);
  }

  if (!anyFront)
  {
    return {{}, polygon};
  }
  if (!anyBack)
  {
    return {polygon, {}};
  }

  auto result = SplitPolygon{};
  for (size_t i = 0; i < n; ++i)
  {
    const auto& current = polygon[i];
    const auto& next = polygon[(i + 1) % n];
    const auto currentDistance = distances[i];
    const auto nextDistance = distances[(i + 1) % n];

    if (currentDistance > eps)
    {
      result.outsideFront.push_back(current);
    }
    else if (currentDistance < -eps)
    {
      result.insideBack.push_back(current);
    }
    else
    {
      result.outsideFront.push_back(current);
      result.insideBack.push_back(current);
    }

    if (
      (currentDistance > eps && nextDistance < -eps)
      || (currentDistance < -eps && nextDistance > eps))
    {
      const auto t = currentDistance / (currentDistance - nextDistance);
      const auto intersection = snapNearInteger(current + t * (next - current));
      result.outsideFront.push_back(intersection);
      result.insideBack.push_back(intersection);
    }
  }

  return result;
}

// Whether the given brush has a face in the same plane as the given plane and facing the
// same way.
bool hasCoplanarFaceWithSameNormal(const vm::plane3d& plane, const Brush& brush)
{
  return std::ranges::any_of(brush.faces(), [&](const auto& face) {
    const auto& other = face.boundary();
    return vm::dot(plane.normal, other.normal) > 1.0 - CoplanarNormalEpsilon
           && std::abs(plane.distance - other.distance) < PlaneDistanceEpsilon;
  });
}

/*
 * Removes the part of each given convex polygon that lies inside the given convex brush.
 * Each polygon is clipped sequentially by the brush's face planes: the part outside a
 * plane is kept as a result piece, and the rest is clipped further. Whatever remains after
 * all planes lies inside the brush (or on its boundary) and is discarded.
 *
 * A face touching a face of the brush back to back lies on that face's plane and therefore
 * counts as inside, so the touching portion is discarded as an internal seam.
 */
std::vector<Polygon> subtractBrush(const std::vector<Polygon>& pieces, const Brush& brush)
{
  auto result = std::vector<Polygon>{};
  for (const auto& piece : pieces)
  {
    auto inside = piece;
    for (const auto& face : brush.faces())
    {
      auto [outsideFront, insideBack] = splitPolygonByPlane(inside, face.boundary());
      if (isValidPiece(outsideFront))
      {
        result.push_back(std::move(outsideFront));
      }
      inside = std::move(insideBack);
      if (inside.size() < 3)
      {
        break;
      }
    }
  }
  return result;
}

std::vector<OuterPolygon> extractOuterSurface(const std::vector<const Brush*>& brushes)
{
  auto result = std::vector<OuterPolygon>{};

  for (size_t i = 0; i < brushes.size(); ++i)
  {
    for (const auto& face : brushes[i]->faces())
    {
      auto initialPolygon = face.vertexPositions();
      if (initialPolygon.size() < 3)
      {
        continue;
      }
      std::ranges::reverse(initialPolygon);

      const auto& plane = face.boundary();
      const auto initialBounds = polygonBounds(initialPolygon);

      auto pieces = std::vector<Polygon>{std::move(initialPolygon)};
      for (size_t j = 0; j < brushes.size() && !pieces.empty(); ++j)
      {
        if (j == i)
        {
          continue;
        }

        const auto& other = *brushes[j];
        if (!initialBounds.intersects(other.bounds().expand(PlaneDistanceEpsilon)))
        {
          continue;
        }

        // A face lying in the same plane as a face of the other brush and facing the same
        // way cannot be buried in that brush; it can only overlap the other face. Both
        // copies of such duplicate surfaces are only clipped by the brush with the lower
        // index, so that exactly one of them survives.
        if (j > i && hasCoplanarFaceWithSameNormal(plane, other))
        {
          continue;
        }

        pieces = subtractBrush(pieces, other);
      }

      for (auto& piece : pieces)
      {
        result.push_back(OuterPolygon{std::move(piece), plane, face.materialName(), &face});
      }
    }
  }

  return result;
}

/*
 * Stage 2: coplanar seam & collinear vertex removal
 */

Polygon removeDuplicateVertices(const Polygon& vertices)
{
  auto result = Polygon{};
  result.reserve(vertices.size());
  for (const auto& vertex : vertices)
  {
    if (result.empty() || !approxEqual(vertex, result.back()))
    {
      result.push_back(vertex);
    }
  }
  while (result.size() > 1 && approxEqual(result.front(), result.back()))
  {
    result.pop_back();
  }
  return result;
}

/*
 * Removes consecutive duplicate vertices and vertices in the middle of a straight edge.
 * Collinearity does not depend on the winding, so the normal is not needed for it; it is
 * part of the signature to keep it alongside the other polygon helpers that do need it.
 */
void pruneCollinearVertices(Polygon& verts, [[maybe_unused]] const vm::vec3d& normal)
{
  verts = removeDuplicateVertices(verts);

  auto changed = true;
  while (changed && verts.size() >= 3)
  {
    changed = false;
    for (size_t i = 0; i < verts.size() && verts.size() >= 3; ++i)
    {
      const auto n = verts.size();
      const auto& previous = verts[(i + n - 1) % n];
      const auto& current = verts[i];
      const auto& next = verts[(i + 1) % n];

      const auto e1 = current - previous;
      const auto e2 = next - current;
      const auto len1 = vm::length(e1);
      const auto len2 = vm::length(e2);

      if (
        vm::length(vm::cross(e1, e2)) < CollinearEpsilon * len1 * len2
        && vm::dot(e1, e2) > 0.0)
      {
        verts.erase(verts.begin() + static_cast<std::ptrdiff_t>(i));
        changed = true;
        break;
      }
    }

    if (changed)
    {
      verts = removeDuplicateVertices(verts);
    }
  }
}

bool isConvexAt(
  const vm::vec3d& previous,
  const vm::vec3d& current,
  const vm::vec3d& next,
  const vm::vec3d& normal)
{
  const auto ePrevious = current - previous;
  const auto eCurrent = next - current;
  return vm::dot(vm::cross(ePrevious, eCurrent), normal)
         >= -ConvexEpsilon * vm::length(ePrevious) * vm::length(eCurrent);
}

// Checks a polygon that is counter-clockwise about the given normal.
bool isValidConvexPolygon(const Polygon& polygon, const vm::vec3d& normal)
{
  const auto n = polygon.size();
  if (n < 3 || vm::dot(areaVector(polygon), normal) <= 0.0)
  {
    return false;
  }

  for (size_t i = 0; i < n; ++i)
  {
    for (size_t j = i + 1; j < n; ++j)
    {
      if (approxEqual(polygon[i], polygon[j]))
      {
        return false;
      }
    }
  }

  for (size_t i = 0; i < n; ++i)
  {
    if (!isConvexAt(polygon[(i + n - 1) % n], polygon[i], polygon[(i + 1) % n], normal))
    {
      return false;
    }
  }

  return true;
}

/*
 * Merges two polygons that share an edge in opposite directions (as two neighbouring
 * polygons with the same winding do) if the result is convex. The shared edge runs from
 * a[ia] to a[ia + 1] in a and from b[ib] to b[ib + 1] in b. The merged polygon walks all
 * of a starting after the shared edge, and then the rest of b between the shared edge's
 * end points.
 */
std::optional<Polygon> tryMergePolygons(
  const Polygon& a, const Polygon& b, const vm::vec3d& normal)
{
  const auto na = a.size();
  const auto nb = b.size();

  for (size_t ia = 0; ia < na; ++ia)
  {
    for (size_t ib = 0; ib < nb; ++ib)
    {
      if (
        approxEqual(a[ia], b[(ib + 1) % nb]) && approxEqual(a[(ia + 1) % na], b[ib]))
      {
        auto merged = Polygon{};
        merged.reserve(na + nb - 2);
        for (size_t k = 0; k < na; ++k)
        {
          merged.push_back(a[(ia + 1 + k) % na]);
        }
        for (size_t k = 0; k + 2 < nb; ++k)
        {
          merged.push_back(b[(ib + 2 + k) % nb]);
        }

        pruneCollinearVertices(merged, normal);
        if (
          (merged.size() <= 4 || merged.size() <= std::max(na, nb))
          && isValidConvexPolygon(merged, normal))
        {
          return merged;
        }
      }
    }
  }

  return std::nullopt;
}

bool uvsAreCompatible(const OuterPolygon& lhs, const OuterPolygon& rhs)
{
  if (lhs.sourceFace == rhs.sourceFace)
  {
    return true;
  }
  if (!lhs.sourceFace || !rhs.sourceFace || rhs.vertices.empty())
  {
    return false;
  }

  const auto baseDiff =
    uvAt(*rhs.sourceFace, rhs.vertices.front()) - uvAt(*lhs.sourceFace, rhs.vertices.front());
  const auto intShift = vm::vec2d{std::round(baseDiff.x()), std::round(baseDiff.y())};
  if (vm::length(baseDiff - intShift) > UvContinuityEpsilon)
  {
    return false;
  }

  for (const auto& v : rhs.vertices)
  {
    const auto diff = uvAt(*rhs.sourceFace, v) - uvAt(*lhs.sourceFace, v);
    if (vm::length(diff - intShift) > UvContinuityEpsilon)
    {
      return false;
    }
  }
  return true;
}

bool inSameMergeGroup(const OuterPolygon& lhs, const OuterPolygon& rhs)
{
  return vm::dot(lhs.plane.normal, rhs.plane.normal) > 1.0 - GroupNormalEpsilon
         && std::abs(lhs.plane.distance - rhs.plane.distance) < PlaneDistanceEpsilon
         && lhs.materialName == rhs.materialName && uvsAreCompatible(lhs, rhs);
}

std::vector<OuterPolygon> mergeCoplanarPolygons(std::vector<OuterPolygon> polygons)
{
  // group the polygons by plane and material
  auto groups = std::vector<std::vector<OuterPolygon>>{};
  for (auto& polygon : polygons)
  {
    auto group = std::ranges::find_if(groups, [&](const auto& g) {
      return inSameMergeGroup(g.front(), polygon);
    });
    if (group == groups.end())
    {
      groups.push_back({std::move(polygon)});
    }
    else
    {
      group->push_back(std::move(polygon));
    }
  }

  auto result = std::vector<OuterPolygon>{};
  for (auto& group : groups)
  {
    auto mergedAny = true;
    while (mergedAny)
    {
      mergedAny = false;
      for (size_t a = 0; a < group.size(); ++a)
      {
        for (size_t b = a + 1; b < group.size();)
        {
          if (
            auto merged = tryMergePolygons(
              group[a].vertices, group[b].vertices, windingNormal(group[a])))
          {
            group[a].vertices = std::move(*merged);
            group.erase(group.begin() + static_cast<std::ptrdiff_t>(b));
            mergedAny = true;
            // the merged polygon may now share an edge with a polygon checked earlier
            b = a + 1;
          }
          else
          {
            ++b;
          }
        }
      }
    }

    for (auto& polygon : group)
    {
      pruneCollinearVertices(polygon.vertices, windingNormal(polygon));
      if (isValidPiece(polygon.vertices))
      {
        result.push_back(std::move(polygon));
      }
    }
  }

  return result;
}

/*
 * Stage 3: vertex welding, triangle pair recombination and quad tiling
 */

using CellKey = std::array<std::int64_t, 3>;

struct CellKeyHash
{
  size_t operator()(const CellKey& key) const noexcept
  {
    auto hash = size_t{0};
    for (const auto component : key)
    {
      hash ^= std::hash<std::int64_t>{}(component) + size_t{0x9e3779b9} + (hash << 6)
              + (hash >> 2);
    }
    return hash;
  }
};

/*
 * Clusters positions within WeldEpsilon of each other using a spatial hash grid with a
 * cell size of WeldEpsilon, so that only the 27 cells around a position need to be
 * searched. Each cluster is identified by its index and ends up at the average of its
 * positions.
 */
class VertexWelder
{
private:
  std::unordered_map<CellKey, std::vector<size_t>, CellKeyHash> m_cells;
  std::vector<vm::vec3d> m_representatives;
  std::vector<vm::vec3d> m_sums;
  std::vector<size_t> m_counts;

  static CellKey cellKey(const vm::vec3d& position)
  {
    return {
      static_cast<std::int64_t>(std::floor(position.x() / WeldEpsilon)),
      static_cast<std::int64_t>(std::floor(position.y() / WeldEpsilon)),
      static_cast<std::int64_t>(std::floor(position.z() / WeldEpsilon)),
    };
  }

public:
  size_t add(const vm::vec3d& position)
  {
    const auto key = cellKey(position);
    for (std::int64_t dx = -1; dx <= 1; ++dx)
    {
      for (std::int64_t dy = -1; dy <= 1; ++dy)
      {
        for (std::int64_t dz = -1; dz <= 1; ++dz)
        {
          const auto it = m_cells.find({key[0] + dx, key[1] + dy, key[2] + dz});
          if (it == m_cells.end())
          {
            continue;
          }

          for (const auto id : it->second)
          {
            const auto centroid = m_sums[id] * (1.0 / double(m_counts[id]));
            if (vm::length(centroid - position) < WeldEpsilon)
            {
              m_sums[id] = m_sums[id] + position;
              ++m_counts[id];
              return id;
            }
          }
        }
      }
    }

    const auto id = m_representatives.size();
    m_representatives.push_back(position);
    m_sums.push_back(position);
    m_counts.push_back(1);
    m_cells[key].push_back(id);
    return id;
  }

  std::vector<vm::vec3d> positions() const
  {
    auto result = std::vector<vm::vec3d>{};
    result.reserve(m_sums.size());
    for (size_t id = 0; id < m_sums.size(); ++id)
    {
      result.push_back(m_sums[id] * (1.0 / double(m_counts[id])));
    }
    return result;
  }
};

struct WeldedPolygon
{
  OuterPolygon polygon;
  std::vector<size_t> ids;
};

std::vector<WeldedPolygon> weldVertices(std::vector<OuterPolygon> polygons)
{
  auto welder = VertexWelder{};
  auto allIds = std::vector<std::vector<size_t>>{};
  allIds.reserve(polygons.size());
  for (const auto& polygon : polygons)
  {
    auto ids = std::vector<size_t>{};
    ids.reserve(polygon.vertices.size());
    for (const auto& vertex : polygon.vertices)
    {
      ids.push_back(welder.add(vertex));
    }
    allIds.push_back(std::move(ids));
  }

  const auto positions = welder.positions();

  auto result = std::vector<WeldedPolygon>{};
  result.reserve(polygons.size());
  for (size_t i = 0; i < polygons.size(); ++i)
  {
    // welding may have collapsed some edges
    auto ids = std::vector<size_t>{};
    for (const auto id : allIds[i])
    {
      if (ids.empty() || ids.back() != id)
      {
        ids.push_back(id);
      }
    }
    while (ids.size() > 1 && ids.front() == ids.back())
    {
      ids.pop_back();
    }
    if (ids.size() < 3)
    {
      continue;
    }

    // Reject bow-tie polygons where welding collapsed non-adjacent vertices to the same ID
    auto hasDuplicateId = false;
    for (size_t a = 0; a < ids.size() && !hasDuplicateId; ++a)
    {
      for (size_t b = a + 1; b < ids.size(); ++b)
      {
        if (ids[a] == ids[b])
        {
          hasDuplicateId = true;
          break;
        }
      }
    }
    if (hasDuplicateId)
    {
      continue;
    }

    auto polygon = std::move(polygons[i]);
    polygon.vertices.clear();
    for (const auto id : ids)
    {
      polygon.vertices.push_back(positions[id]);
    }
    if (!isValidPiece(polygon.vertices) || !isValidConvexPolygon(polygon.vertices, windingNormal(polygon)))
    {
      continue;
    }
    result.push_back(WeldedPolygon{std::move(polygon), std::move(ids)});
  }

  return result;
}

/*
 * Splits any polygon edge that passes through another welded vertex (T-junction) so
 * neighboring polygons share exact topological edges without hairline cracks.
 */
void resolveTJunctions(
  std::vector<WeldedPolygon>& polygons, const std::vector<vm::vec3d>& positions)
{
  if (polygons.size() < 2 || positions.empty())
  {
    return;
  }

  for (auto& welded : polygons)
  {
    const auto polyBounds = polygonBounds(welded.polygon.vertices).expand(WeldEpsilon);
    auto candidates = std::vector<size_t>{};
    for (size_t id = 0; id < positions.size(); ++id)
    {
      if (
        polyBounds.contains(positions[id])
        && std::ranges::find(welded.ids, id) == welded.ids.end())
      {
        candidates.push_back(id);
      }
    }
    if (candidates.empty())
    {
      continue;
    }

    auto newIds = std::vector<size_t>{};
    auto newVerts = Polygon{};
    const auto n = welded.ids.size();
    for (size_t i = 0; i < n; ++i)
    {
      const auto idA = welded.ids[i];
      const auto idB = welded.ids[(i + 1) % n];
      const auto& pA = positions[idA];
      const auto& pB = positions[idB];
      newIds.push_back(idA);
      newVerts.push_back(pA);

      const auto edge = pB - pA;
      const auto edgeLenSq = vm::squared_length(edge);
      if (edgeLenSq <= WeldEpsilon * WeldEpsilon)
      {
        continue;
      }

      auto splits = std::vector<std::pair<double, size_t>>{};
      for (const auto candId : candidates)
      {
        const auto& pV = positions[candId];
        const auto t = vm::dot(pV - pA, edge) / edgeLenSq;
        if (t <= 1e-4 || t >= 1.0 - 1e-4)
        {
          continue;
        }
        const auto proj = pA + t * edge;
        if (vm::length(pV - proj) < WeldEpsilon)
        {
          splits.emplace_back(t, candId);
        }
      }

      if (!splits.empty())
      {
        std::ranges::sort(splits, [](const auto& lhs, const auto& rhs) {
          return lhs.first < rhs.first;
        });
        for (const auto& [_, splitId] : splits)
        {
          if (newIds.back() != splitId)
          {
            newIds.push_back(splitId);
            newVerts.push_back(positions[splitId]);
          }
        }
      }
    }

    if (newIds.size() > welded.ids.size())
    {
      welded.ids = std::move(newIds);
      welded.polygon.vertices = std::move(newVerts);
    }
  }
}

/*
 * A quad tile is a bilinear quad that becomes one 3x3 sub-surface of a patch. Its control
 * points are stored as a row-major 3x3 grid with the corners c0 = (0, 0), c1 = (0, 2),
 * c2 = (2, 2) and c3 = (2, 0), the edge midpoints between them, and the center (1, 1).
 * A triangle is stored as a degenerate tile with c2 == c3.
 */
struct QuadTile
{
  std::array<size_t, 4> ids;
  std::array<vm::vec3d, 4> corners;
  std::array<BezierPatch::Point, 9> grid;
  vm::vec3d normal;
  std::string materialName;
  double area;
};

constexpr size_t gridIndex(const size_t row, const size_t col)
{
  return row * 3 + col;
}

BezierPatch::Point makePoint(const vm::vec3d& position, const vm::vec2d& uv)
{
  return BezierPatch::Point{position.x(), position.y(), position.z(), uv.x(), uv.y()};
}

/*
 * Creates a tile from its corners and its center. The faces map each control point of
 * the 3x3 grid to the face whose UV projection is used for it.
 */
QuadTile makeTile(
  const std::array<size_t, 4>& ids,
  const std::array<vm::vec3d, 4>& corners,
  const vm::vec3d& center,
  const vm::vec3d& normal,
  const std::string& materialName,
  const std::array<const BrushFace*, 9>& faces)
{
  const auto& [c0, c1, c2, c3] = corners;

  auto positions = std::array<vm::vec3d, 9>{};
  positions[gridIndex(0, 0)] = c0;
  positions[gridIndex(0, 1)] = 0.5 * (c0 + c1);
  positions[gridIndex(0, 2)] = c1;
  positions[gridIndex(1, 0)] = 0.5 * (c3 + c0);
  positions[gridIndex(1, 1)] = center;
  positions[gridIndex(1, 2)] = 0.5 * (c1 + c2);
  positions[gridIndex(2, 0)] = c3;
  positions[gridIndex(2, 1)] = 0.5 * (c2 + c3);
  positions[gridIndex(2, 2)] = c2;

  auto grid = std::array<BezierPatch::Point, 9>{};
  for (size_t i = 0; i < 9; ++i)
  {
    grid[i] = makePoint(positions[i], uvAt(*faces[i], positions[i]));
  }

  const auto area = 0.5 * vm::length(vm::cross(c2 - c0, c3 - c1));
  return QuadTile{ids, corners, grid, normal, materialName, area};
}

QuadTile makeTile(
  const std::array<size_t, 4>& ids,
  const std::vector<vm::vec3d>& positions,
  const OuterPolygon& polygon)
{
  const auto corners = std::array<vm::vec3d, 4>{
    positions[ids[0]], positions[ids[1]], positions[ids[2]], positions[ids[3]]};
  const auto center = 0.25 * (corners[0] + corners[1] + corners[2] + corners[3]);

  auto faces = std::array<const BrushFace*, 9>{};
  faces.fill(polygon.sourceFace);

  return makeTile(
    ids, corners, center, polygon.plane.normal, polygon.materialName, faces);
}

double measureQuadAngle(
  const vm::vec3d& v0, const vm::vec3d& v1, const vm::vec3d& v2, const vm::vec3d& normal)
{
  return vm::measure_angle(v0 - v1, v2 - v1, normal);
}

// The same symmetry score that createPatch uses to choose the first quad of a polygon:
// the variance of the inner angles, then of the edge lengths.
std::tuple<double, double> quadSymmetryScore(
  const vm::vec3d& v0,
  const vm::vec3d& v1,
  const vm::vec3d& v2,
  const vm::vec3d& v3,
  const vm::vec3d& normal)
{
  const auto angleScore = vm::variance(
    measureQuadAngle(v3, v0, v1, normal),
    measureQuadAngle(v0, v1, v2, normal),
    measureQuadAngle(v1, v2, v3, normal),
    measureQuadAngle(v2, v3, v0, normal));
  const auto edgeScore = vm::variance(
    vm::length(v1 - v0), vm::length(v2 - v1), vm::length(v3 - v2), vm::length(v0 - v3));
  return {angleScore, edgeScore};
}

/*
 * Cuts a polygon with more than 4 vertices into a symmetric strip of quads in the same
 * way as createPatch: the first quad is the most symmetric run of 4 consecutive vertices,
 * and every further quad extends the previous one by a vertex on each side of their
 * shared diagonal. A single leftover vertex becomes the apex of a degenerate tile.
 */
void appendPolygonStripTiles(
  const WeldedPolygon& welded,
  const std::vector<vm::vec3d>& positions,
  std::vector<QuadTile>& tiles)
{
  const auto& polygon = welded.polygon;
  const auto n = welded.ids.size();

  // the vertices are already in createPatch's order, so they are not reversed here
  auto bestStart = size_t{0};
  auto bestScore = std::tuple{
    std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
  for (size_t i = 0; i < n; ++i)
  {
    const auto& v0 = polygon.vertices[i];
    const auto& v1 = polygon.vertices[(i + 1) % n];
    const auto& v2 = polygon.vertices[(i + 2) % n];
    const auto& v3 = polygon.vertices[(i + 3) % n];
    const double area = 0.5 * vm::length(vm::cross(v2 - v0, v3 - v1));
    if (area <= MinPolygonArea)
    {
      continue;
    }
    const auto score = quadSymmetryScore(v0, v1, v2, v3, polygon.plane.normal);
    if (score < bestScore)
    {
      bestScore = score;
      bestStart = i;
    }
  }

  const auto id = [&](const size_t i) { return welded.ids[(bestStart + i) % n]; };

  tiles.push_back(makeTile({id(0), id(1), id(2), id(3)}, positions, polygon));

  auto lo = size_t{0};
  auto hi = size_t{3};
  auto remaining = n - 4;

  while (remaining >= 2)
  {
    const auto newLo = (lo + n - 1) % n;
    const auto newHi = (hi + 1) % n;
    tiles.push_back(makeTile({id(newLo), id(lo), id(hi), id(newHi)}, positions, polygon));
    lo = newLo;
    hi = newHi;
    remaining -= 2;
  }

  if (remaining == 1)
  {
    const auto last = (hi + 1) % n;
    tiles.push_back(makeTile({id(hi), id(last), id(lo), id(lo)}, positions, polygon));
  }
}

using UndirectedEdge = std::pair<size_t, size_t>;

UndirectedEdge undirectedEdge(const size_t a, const size_t b)
{
  return {std::min(a, b), std::max(a, b)};
}

/*
 * Recombines pairs of triangles that were split from a quad, as in triangulated terrain.
 * Two triangles are recombined if they share an edge that no other polygon shares, have
 * the same material, meet at a smooth dihedral angle, do not touch a vertex where many
 * triangles meet (like the apex of a cone), and together form a convex quad.
 *
 * Returns the tiles of the recombined pairs and marks the triangles that were used.
 */
std::vector<QuadTile> recombineTrianglePairs(
  const std::vector<WeldedPolygon>& polygons,
  const std::vector<vm::vec3d>& positions,
  const std::vector<size_t>& triangleValence,
  std::vector<bool>& paired)
{
  auto edgeOwners = std::map<UndirectedEdge, std::vector<size_t>>{};
  for (size_t i = 0; i < polygons.size(); ++i)
  {
    const auto& ids = polygons[i].ids;
    for (size_t k = 0; k < ids.size(); ++k)
    {
      edgeOwners[undirectedEdge(ids[k], ids[(k + 1) % ids.size()])].push_back(i);
    }
  }

  const auto isTriangle = [&](const size_t i) { return polygons[i].ids.size() == 3; };
  const auto touchesHighValence = [&](const size_t i) {
    return std::ranges::any_of(polygons[i].ids, [&](const auto id) {
      return triangleValence[id] >= TerrainMaxValence;
    });
  };
  const auto thirdVertex = [&](const size_t i, const size_t a, const size_t b) {
    for (const auto id : polygons[i].ids)
    {
      if (id != a && id != b)
      {
        return id;
      }
    }
    return polygons[i].ids.front();
  };

  auto tiles = std::vector<QuadTile>{};
  for (size_t t1 = 0; t1 < polygons.size(); ++t1)
  {
    if (paired[t1] || !isTriangle(t1) || touchesHighValence(t1))
    {
      continue;
    }

    const auto& first = polygons[t1];
    const auto n1 = first.polygon.plane.normal;

    auto best = std::optional<std::tuple<size_t, std::array<size_t, 4>, vm::vec3d>>{};
    auto bestDot = TerrainMinDot;

    for (size_t k = 0; k < 3; ++k)
    {
      // in t1, the shared edge runs from b to a, so in t2, it runs from a to b
      const auto b = first.ids[k];
      const auto a = first.ids[(k + 1) % 3];
      const auto& owners = edgeOwners[undirectedEdge(a, b)];
      if (owners.size() != 2)
      {
        continue;
      }

      const auto t2 = owners[0] == t1 ? owners[1] : owners[0];
      if (t2 == t1 || paired[t2] || !isTriangle(t2) || touchesHighValence(t2))
      {
        continue;
      }

      const auto& second = polygons[t2];
      if (second.polygon.materialName != first.polygon.materialName)
      {
        continue;
      }

      // Require continuous UVs along the shared diagonal (a, b) modulo integer shifts
      if (first.polygon.sourceFace && second.polygon.sourceFace)
      {
        const auto dA =
          uvAt(*second.polygon.sourceFace, positions[a])
          - uvAt(*first.polygon.sourceFace, positions[a]);
        const auto dB =
          uvAt(*second.polygon.sourceFace, positions[b])
          - uvAt(*first.polygon.sourceFace, positions[b]);
        const auto intShift = vm::vec2d{std::round(dA.x()), std::round(dA.y())};
        if (
          vm::length(dA - dB) > UvContinuityEpsilon
          || vm::length(dA - intShift) > UvContinuityEpsilon)
        {
          continue;
        }
      }

      // the edge must run in the opposite direction in t2
      const auto& ids2 = second.ids;
      const auto oppositeEdge = std::ranges::any_of(std::array{0u, 1u, 2u}, [&](auto j) {
        return ids2[j] == a && ids2[(j + 1) % 3] == b;
      });
      if (!oppositeEdge)
      {
        continue;
      }

      const auto n2 = second.polygon.plane.normal;
      const auto dot = vm::dot(n1, n2);
      if (dot <= bestDot)
      {
        continue;
      }

      // t1 runs b -> a -> d, t2 runs a -> b -> c, so their union runs a -> d -> b -> c
      const auto d = thirdVertex(t1, a, b);
      const auto c = thirdVertex(t2, a, b);
      const auto quad = std::array<size_t, 4>{a, d, b, c};

      const auto normal = vm::normalize(n1 + n2);
      const auto convex = std::ranges::all_of(std::array{0u, 1u, 2u, 3u}, [&](auto j) {
        const auto& previous = positions[quad[(j + 3) % 4]];
        const auto& current = positions[quad[j]];
        const auto& next = positions[quad[(j + 1) % 4]];
        const auto ePrevious = current - previous;
        const auto eCurrent = next - current;
        // the dot product with the normal equals that of the projected edges
        return vm::dot(vm::cross(ePrevious, eCurrent), -normal)
               > ConvexEpsilon * vm::length(ePrevious) * vm::length(eCurrent);
      });
      if (!convex)
      {
        continue;
      }

      best = std::tuple{t2, quad, normal};
      bestDot = dot;
    }

    if (best)
    {
      const auto& [t2, quad, normal] = *best;
      paired[t1] = true;
      paired[t2] = true;

      const auto corners = std::array<vm::vec3d, 4>{
        positions[quad[0]], positions[quad[1]], positions[quad[2]], positions[quad[3]]};
      const auto center = 0.5 * (corners[0] + corners[2]);

      // c0 -> c1 -> c2 belongs to t1 (a -> d -> b), c2 -> c3 -> c0 to t2 (b -> c -> a);
      // the shared diagonal and the center use t1's projection
      const auto* face1 = polygons[t1].polygon.sourceFace;
      const auto* face2 = polygons[t2].polygon.sourceFace;
      auto faces = std::array<const BrushFace*, 9>{};
      faces.fill(face1);
      faces[gridIndex(2, 0)] = face2;
      faces[gridIndex(2, 1)] = face2;
      faces[gridIndex(1, 0)] = face2;

      tiles.push_back(makeTile(
        quad, corners, center, normal, polygons[t1].polygon.materialName, faces));
    }
  }

  return tiles;
}

bool pointInsideConvexPolygon(
  const Polygon& vertices, const vm::vec3d& point, const vm::vec3d& wNormal)
{
  const auto n = vertices.size();
  for (size_t i = 0; i < n; ++i)
  {
    const auto& a = vertices[i];
    const auto& b = vertices[(i + 1) % n];
    const auto e = b - a;
    const auto len = vm::length(e);
    if (len <= VertexEpsilon)
    {
      continue;
    }
    if (vm::dot(vm::cross(e, point - a), wNormal) < -1e-4 * len)
    {
      return false;
    }
  }
  return true;
}

size_t findOrAddWeldedPosition(
  std::vector<vm::vec3d>& positions, const vm::vec3d& pos)
{
  for (size_t i = 0; i < positions.size(); ++i)
  {
    if (vm::length(positions[i] - pos) < WeldEpsilon)
    {
      return i;
    }
  }
  const auto id = positions.size();
  positions.push_back(pos);
  return id;
}

/*
 * For coplanar rectilinear groups (such as L- or U-shaped clipped wall/floor faces) with
 * multiple pieces or polygons having >4 vertices, decomposes the region into aligned
 * rectangular quad cells so GridWelder can fuse them cleanly with zero corner triangles.
 */
bool tryEmitRectilinearGroupTiles(
  const std::vector<size_t>& groupIndices,
  const std::vector<WeldedPolygon>& polygons,
  std::vector<vm::vec3d>& positions,
  std::vector<QuadTile>& tiles)
{
  if (groupIndices.empty())
  {
    return false;
  }

  // Keep simple single 4-vertex rectangles and triangles on the fast path
  if (groupIndices.size() == 1 && polygons[groupIndices.front()].ids.size() <= 4)
  {
    return false;
  }

  const auto& refPoly = polygons[groupIndices.front()].polygon;
  const auto normal = refPoly.plane.normal;

  // Pick longest edge in the group as uAxis
  auto bestEdge = vm::vec3d{};
  double bestLenSq = 0.0;
  for (const auto idx : groupIndices)
  {
    const auto& verts = polygons[idx].polygon.vertices;
    for (size_t i = 0; i < verts.size(); ++i)
    {
      const auto e = verts[(i + 1) % verts.size()] - verts[i];
      const double lenSq = vm::squared_length(e);
      if (lenSq > bestLenSq)
      {
        bestLenSq = lenSq;
        bestEdge = e;
      }
    }
  }
  if (bestLenSq <= VertexEpsilon * VertexEpsilon)
  {
    return false;
  }

  const auto uAxis = vm::normalize(bestEdge);
  const auto vCross = vm::cross(normal, uAxis);
  if (vm::squared_length(vCross) <= 1e-12)
  {
    return false;
  }
  const auto vAxis = vm::normalize(vCross);

  // Verify every edge in the group is aligned to uAxis or vAxis
  auto uVals = std::vector<double>{};
  auto vVals = std::vector<double>{};
  for (const auto idx : groupIndices)
  {
    const auto& verts = polygons[idx].polygon.vertices;
    for (size_t i = 0; i < verts.size(); ++i)
    {
      const auto& a = verts[i];
      const auto& b = verts[(i + 1) % verts.size()];
      const auto e = b - a;
      const double len = vm::length(e);
      if (len <= VertexEpsilon)
      {
        continue;
      }
      const auto dir = e / len;
      const double du = std::abs(vm::dot(dir, uAxis));
      const double dv = std::abs(vm::dot(dir, vAxis));
      if (du > CollinearEpsilon && dv > CollinearEpsilon)
      {
        return false;
      }
      uVals.push_back(vm::dot(a, uAxis));
      vVals.push_back(vm::dot(a, vAxis));
    }
  }

  const auto dedupeSorted = [](std::vector<double>& vals) {
    std::ranges::sort(vals);
    auto out = std::vector<double>{};
    for (const double v : vals)
    {
      if (out.empty() || v - out.back() > WeldEpsilon)
      {
        out.push_back(v);
      }
    }
    vals = std::move(out);
  };
  dedupeSorted(uVals);
  dedupeSorted(vVals);

  if (uVals.size() < 2 || vVals.size() < 2 || uVals.size() * vVals.size() > 4096)
  {
    return false;
  }

  const auto& anchor = refPoly.vertices.front();
  const auto planeOrigin =
    anchor - vm::dot(anchor, uAxis) * uAxis - vm::dot(anchor, vAxis) * vAxis;
  const auto wNormal = windingNormal(refPoly);

  auto emitted = std::vector<QuadTile>{};
  for (size_t ui = 0; ui + 1 < uVals.size(); ++ui)
  {
    for (size_t vi = 0; vi + 1 < vVals.size(); ++vi)
    {
      const double uMid = 0.5 * (uVals[ui] + uVals[ui + 1]);
      const double vMid = 0.5 * (vVals[vi] + vVals[vi + 1]);
      const auto center = planeOrigin + uMid * uAxis + vMid * vAxis;

      const OuterPolygon* owner = nullptr;
      for (const auto idx : groupIndices)
      {
        if (pointInsideConvexPolygon(polygons[idx].polygon.vertices, center, wNormal))
        {
          owner = &polygons[idx].polygon;
          break;
        }
      }
      if (!owner)
      {
        continue;
      }

      // CW order about +normal: cross(c3 - c0, c1 - c0) = uAxis x vAxis = +normal
      const auto p0 = planeOrigin + uVals[ui] * uAxis + vVals[vi] * vAxis;
      const auto p1 = planeOrigin + uVals[ui] * uAxis + vVals[vi + 1] * vAxis;
      const auto p2 = planeOrigin + uVals[ui + 1] * uAxis + vVals[vi + 1] * vAxis;
      const auto p3 = planeOrigin + uVals[ui + 1] * uAxis + vVals[vi] * vAxis;

      const auto id0 = findOrAddWeldedPosition(positions, p0);
      const auto id1 = findOrAddWeldedPosition(positions, p1);
      const auto id2 = findOrAddWeldedPosition(positions, p2);
      const auto id3 = findOrAddWeldedPosition(positions, p3);
      if (id0 == id1 || id1 == id2 || id2 == id3 || id3 == id0)
      {
        continue;
      }

      emitted.push_back(makeTile({id0, id1, id2, id3}, positions, *owner));
    }
  }

  if (emitted.empty())
  {
    return false;
  }

  for (auto& tile : emitted)
  {
    tiles.push_back(std::move(tile));
  }
  return true;
}

std::vector<QuadTile> createTiles(std::vector<OuterPolygon> outerPolygons)
{
  auto polygons = weldVertices(std::move(outerPolygons));

  auto positions = std::vector<vm::vec3d>{};
  for (const auto& polygon : polygons)
  {
    for (size_t k = 0; k < polygon.ids.size(); ++k)
    {
      const auto id = polygon.ids[k];
      if (id >= positions.size())
      {
        positions.resize(id + 1);
      }
      positions[id] = polygon.polygon.vertices[k];
    }
  }

  resolveTJunctions(polygons, positions);

  auto triangleValence = std::vector<size_t>(positions.size(), 0);
  auto edgeOwners = std::map<UndirectedEdge, std::vector<size_t>>{};
  for (size_t i = 0; i < polygons.size(); ++i)
  {
    const auto& ids = polygons[i].ids;
    for (size_t k = 0; k < ids.size(); ++k)
    {
      if (ids.size() == 3)
      {
        ++triangleValence[ids[k]];
      }
      edgeOwners[undirectedEdge(ids[k], ids[(k + 1) % ids.size()])].push_back(i);
    }
  }

  auto paired = std::vector<bool>(polygons.size(), false);
  auto tiles = recombineTrianglePairs(polygons, positions, triangleValence, paired);

  // Group remaining non-triangle polygons by coplanar merge group for rectilinear tiling
  auto coplanarGroups = std::vector<std::vector<size_t>>{};
  for (size_t i = 0; i < polygons.size(); ++i)
  {
    if (paired[i] || polygons[i].ids.size() < 4)
    {
      continue;
    }
    auto it = std::ranges::find_if(coplanarGroups, [&](const auto& g) {
      return inSameMergeGroup(polygons[g.front()].polygon, polygons[i].polygon);
    });
    if (it == coplanarGroups.end())
    {
      coplanarGroups.push_back({i});
    }
    else
    {
      it->push_back(i);
    }
  }

  for (const auto& group : coplanarGroups)
  {
    if (tryEmitRectilinearGroupTiles(group, polygons, positions, tiles))
    {
      for (const auto idx : group)
      {
        paired[idx] = true;
      }
    }
  }

  for (size_t i = 0; i < polygons.size(); ++i)
  {
    if (paired[i])
    {
      continue;
    }

    const auto& welded = polygons[i];
    const auto& ids = welded.ids;
    const auto n = ids.size();
    if (n == 4)
    {
      tiles.push_back(makeTile({ids[0], ids[1], ids[2], ids[3]}, positions, welded.polygon));
    }
    else if (n == 3)
    {
      // Put the base on top (c0 -> c1) and collapse the apex on the bottom (c2 == c3), so
      // that the ribs become the left and right sides. Choosing the vertex shared by the
      // most triangles as the apex lets all side triangles of a cone line up in one row.
      auto apex = size_t{0};
      for (size_t k = 1; k < 3; ++k)
      {
        if (triangleValence[ids[k]] > triangleValence[ids[apex]])
        {
          apex = k;
        }
      }
      tiles.push_back(makeTile(
        {ids[(apex + 1) % 3], ids[(apex + 2) % 3], ids[apex], ids[apex]},
        positions,
        welded.polygon));
    }
    else if (n > 4)
    {
      // For odd non-rectilinear polygons, split the longest unshared edge at its midpoint
      // to make n even and avoid emitting an unnecessary degenerate corner triangle.
      if (n % 2 == 1)
      {
        auto bestEdgeIdx = std::optional<size_t>{};
        double bestLenSq = 0.0;
        for (size_t k = 0; k < n; ++k)
        {
          const auto idA = ids[k];
          const auto idB = ids[(k + 1) % n];
          const auto it = edgeOwners.find(undirectedEdge(idA, idB));
          if (it != edgeOwners.end() && it->second.size() == 1)
          {
            const double lenSq = vm::squared_distance(positions[idA], positions[idB]);
            if (lenSq > bestLenSq)
            {
              bestLenSq = lenSq;
              bestEdgeIdx = k;
            }
          }
        }
        if (bestEdgeIdx && bestLenSq > 4.0 * VertexEpsilon * VertexEpsilon)
        {
          auto evenWelded = welded;
          const auto idA = ids[*bestEdgeIdx];
          const auto idB = ids[(*bestEdgeIdx + 1) % n];
          const auto midPos = 0.5 * (positions[idA] + positions[idB]);
          const auto midId = findOrAddWeldedPosition(positions, midPos);
          const auto insertOffset = static_cast<std::ptrdiff_t>(*bestEdgeIdx + 1);
          evenWelded.ids.insert(evenWelded.ids.begin() + insertOffset, midId);
          evenWelded.polygon.vertices.insert(
            evenWelded.polygon.vertices.begin() + insertOffset, positions[midId]);
          appendPolygonStripTiles(evenWelded, positions, tiles);
          continue;
        }
      }
      appendPolygonStripTiles(welded, positions, tiles);
    }
  }

  return tiles;
}

/*
 * Stage 4: rectangular patch grid welder
 *
 * A tile is placed into a grid with a rotation rot in [0, 4): the rotated tile's corner k
 * is the tile's corner (k + rot) % 4. The sides of a (rotated) tile are Top = c0 -> c1,
 * Right = c1 -> c2, Bottom = c2 -> c3 and Left = c3 -> c0, so side s of a tile rotated by
 * rot is the tile's original side (s + rot) % 4.
 */

constexpr size_t Top = 0;
constexpr size_t Right = 1;
constexpr size_t Bottom = 2;
constexpr size_t Left = 3;

struct PlacedTile
{
  size_t tileIndex;
  size_t rot;
  vm::vec2d uvShift{0.0, 0.0};
};

using DirectedEdge = std::pair<size_t, size_t>;

class GridWelder
{
private:
  const std::vector<QuadTile>& m_tiles;
  double m_creaseMinDot;
  // maps each non-degenerate directed tile edge to the tiles and original sides having it
  std::map<DirectedEdge, std::vector<std::pair<size_t, size_t>>> m_edges;
  std::vector<bool> m_used;
  std::vector<size_t> m_neighborCounts;

public:
  explicit GridWelder(const std::vector<QuadTile>& tiles, const double creaseAngleDegrees)
    : m_tiles{tiles}
    , m_creaseMinDot{std::cos(vm::to_radians(std::clamp(creaseAngleDegrees, 0.0, 180.0)))}
    , m_used(tiles.size(), false)
    , m_neighborCounts(tiles.size(), 0)
  {
    for (size_t t = 0; t < m_tiles.size(); ++t)
    {
      for (size_t side = 0; side < 4; ++side)
      {
        if (isDegenerate(t, side))
        {
          continue;
        }
        const auto& ids = m_tiles[t].ids;
        m_edges[{ids[side], ids[(side + 1) % 4]}].emplace_back(t, side);
      }
    }

    for (size_t t = 0; t < m_tiles.size(); ++t)
    {
      updateNeighborCount(t);
    }
  }

  std::vector<BezierPatch> weld()
  {
    auto patches = std::vector<BezierPatch>{};
    while (auto seed = selectSeed())
    {
      const auto grid = growGrid(*seed);
      patches.push_back(emitPatch(grid));

      for (const auto& row : grid)
      {
        for (const auto& placed : row)
        {
          updateNeighborCountsAround(placed.tileIndex);
        }
      }
    }
    return patches;
  }

private:
  bool isDegenerate(const size_t tileIndex, const size_t originalSide) const
  {
    const auto& tile = m_tiles[tileIndex];
    const auto from = originalSide;
    const auto to = (originalSide + 1) % 4;
    return tile.ids[from] == tile.ids[to]
           || vm::length(tile.corners[to] - tile.corners[from]) <= VertexEpsilon;
  }

  static size_t cornerOf(const size_t rot, const size_t k) { return (k + rot) % 4; }

  size_t cornerId(const PlacedTile& placed, const size_t k) const
  {
    return m_tiles[placed.tileIndex].ids[cornerOf(placed.rot, k)];
  }

  static size_t cornerGridIndex(const size_t corner)
  {
    static constexpr auto cornerIdx = std::array<size_t, 4>{
      gridIndex(0, 0),
      gridIndex(0, 2),
      gridIndex(2, 2),
      gridIndex(2, 0),
    };
    return cornerIdx[corner % 4];
  }

  vm::vec2d rawCornerUv(const size_t tileIndex, const size_t originalCorner) const
  {
    const auto& pt = m_tiles[tileIndex].grid[cornerGridIndex(originalCorner)];
    return vm::vec2d{pt[3], pt[4]};
  }

  /*
   * Finds an unused tile that can be placed next to the given side of the given placed
   * tile, that is, a tile with the same material, compatible crease angle, and a rotation
   * such that its opposite side runs along the same edge in the reverse direction.
   * Prefers the neighbor whose normal is closest to the tile's normal, and computes any
   * integer UV tile shift needed to keep wrapped seams continuous.
   */
  std::optional<PlacedTile> findMatchingNeighbor(
    const PlacedTile& placed, const size_t side) const
  {
    const auto originalSide = cornerOf(placed.rot, side);
    if (isDegenerate(placed.tileIndex, originalSide))
    {
      return std::nullopt;
    }

    const auto& tile = m_tiles[placed.tileIndex];
    const auto from = tile.ids[originalSide];
    const auto to = tile.ids[(originalSide + 1) % 4];

    const auto it = m_edges.find({to, from});
    if (it == m_edges.end())
    {
      return std::nullopt;
    }

    const auto oppositeSide = (side + 2) % 4;
    const auto tileFromUv = rawCornerUv(placed.tileIndex, originalSide) - placed.uvShift;
    const auto tileToUv =
      rawCornerUv(placed.tileIndex, (originalSide + 1) % 4) - placed.uvShift;

    auto best = std::optional<PlacedTile>{};
    auto bestDot = m_creaseMinDot - 1e-9;
    for (const auto& [otherIndex, otherSide] : it->second)
    {
      if (otherIndex == placed.tileIndex || m_used[otherIndex])
      {
        continue;
      }

      const auto& other = m_tiles[otherIndex];
      if (other.materialName != tile.materialName)
      {
        continue;
      }

      const auto dot = vm::dot(tile.normal, other.normal);
      if (dot < m_creaseMinDot - 1e-9 || dot <= bestDot)
      {
        continue;
      }

      // In other, edge otherSide runs to -> from, so corner otherSide matches 'to' and
      // corner (otherSide + 1) % 4 matches 'from'.
      const auto otherToUv = rawCornerUv(otherIndex, otherSide);
      const auto otherFromUv = rawCornerUv(otherIndex, (otherSide + 1) % 4);
      const auto diffFrom = otherFromUv - tileFromUv;
      const auto diffTo = otherToUv - tileToUv;
      const auto intShift =
        vm::vec2d{std::round(diffFrom.x()), std::round(diffFrom.y())};
      const bool uvContinuous =
        vm::length(diffFrom - diffTo) <= UvContinuityEpsilon
        && vm::length(diffFrom - intShift) <= UvContinuityEpsilon;

      // Reject welding coplanar faces whose UV projections disagree non-integrally
      if (dot > 1.0 - GroupNormalEpsilon && !uvContinuous)
      {
        continue;
      }

      auto uvShift = vm::vec2d{0.0, 0.0};
      if (uvContinuous)
      {
        uvShift = intShift;
      }
      else if (
        vm::length(diffFrom - intShift) <= 0.15 && vm::length(diffTo - intShift) <= 0.15)
      {
        uvShift = intShift;
      }

      // the rotated opposite side must be the other tile's original side
      best = PlacedTile{otherIndex, (otherSide + 4 - oppositeSide) % 4, uvShift};
      bestDot = dot;
    }

    return best;
  }

  void updateNeighborCount(const size_t tileIndex)
  {
    auto count = size_t{0};
    for (size_t side = 0; side < 4; ++side)
    {
      if (findMatchingNeighbor({tileIndex, 0}, side))
      {
        ++count;
      }
    }
    m_neighborCounts[tileIndex] = count;
  }

  void updateNeighborCountsAround(const size_t tileIndex)
  {
    const auto& ids = m_tiles[tileIndex].ids;
    for (size_t side = 0; side < 4; ++side)
    {
      const auto it = m_edges.find({ids[(side + 1) % 4], ids[side]});
      if (it != m_edges.end())
      {
        for (const auto& entry : it->second)
        {
          if (!m_used[entry.first])
          {
            updateNeighborCount(entry.first);
          }
        }
      }
    }
  }

  /*
   * Prefers the unused tile with the fewest (but at least one) neighbors, breaking ties by
   * the largest area, so that grids grow from the end of a strip rather than its middle.
   * The seed is rotated so that its smoother neighbors lie to its left and right, which
   * is the direction a grid grows first.
   */
  std::optional<PlacedTile> selectSeed() const
  {
    auto best = std::optional<size_t>{};
    for (size_t t = 0; t < m_tiles.size(); ++t)
    {
      if (m_used[t])
      {
        continue;
      }
      if (!best)
      {
        best = t;
        continue;
      }

      const auto count = m_neighborCounts[t];
      const auto bestCount = m_neighborCounts[*best];
      const auto rank = [](const size_t c) {
        return c == 0 ? std::numeric_limits<size_t>::max() : c;
      };
      if (
        rank(count) < rank(bestCount)
        || (rank(count) == rank(bestCount) && m_tiles[t].area > m_tiles[*best].area))
      {
        best = t;
      }
    }

    if (!best)
    {
      return std::nullopt;
    }

    const auto lateralScore = [&](const size_t rot) {
      auto score = 0.0;
      for (const auto side : {Right, Left})
      {
        if (const auto neighbor = findMatchingNeighbor({*best, rot}, side))
        {
          score +=
            1.0 + vm::dot(m_tiles[*best].normal, m_tiles[neighbor->tileIndex].normal);
        }
      }
      return score;
    };

    const auto rot =
      lateralScore(size_t{1}) > lateralScore(size_t{0}) ? size_t{1} : size_t{0};
    return PlacedTile{*best, rot};
  }

  using Row = std::deque<PlacedTile>;
  using Grid = std::deque<Row>;

  /*
   * Finds a new row next to the given row (below it for Bottom, above it for Top). Every
   * tile of the row must have a distinct unused neighbor on that side, and these
   * neighbors must also fit together side by side. Marks the new row's tiles as used if
   * it is found.
   */
  std::optional<Row> tryGrowRow(const Row& row, const size_t side)
  {
    auto candidates = Row{};
    const auto release = [&]() {
      for (const auto& candidate : candidates)
      {
        m_used[candidate.tileIndex] = false;
      }
    };

    for (const auto& placed : row)
    {
      const auto candidate = findMatchingNeighbor(placed, side);
      if (!candidate)
      {
        release();
        return std::nullopt;
      }
      // mark it as used right away so that the candidates are distinct
      m_used[candidate->tileIndex] = true;
      candidates.push_back(*candidate);
    }

    for (size_t c = 0; c + 1 < candidates.size(); ++c)
    {
      // candidate c's Right side (c1 -> c2) must be candidate c + 1's Left side (c3 -> c0)
      // reversed
      if (
        cornerId(candidates[c], 1) != cornerId(candidates[c + 1], 0)
        || cornerId(candidates[c], 2) != cornerId(candidates[c + 1], 3))
      {
        release();
        return std::nullopt;
      }
    }

    return candidates;
  }

  Grid growGrid(const PlacedTile& seed)
  {
    m_used[seed.tileIndex] = true;
    auto grid = Grid{Row{seed}};
    auto& firstRow = grid.front();

    while (const auto next = findMatchingNeighbor(firstRow.back(), Right))
    {
      m_used[next->tileIndex] = true;
      firstRow.push_back(*next);
    }
    while (const auto previous = findMatchingNeighbor(firstRow.front(), Left))
    {
      m_used[previous->tileIndex] = true;
      firstRow.push_front(*previous);
    }

    auto grew = true;
    while (grew)
    {
      grew = false;
      if (auto below = tryGrowRow(grid.back(), Bottom))
      {
        grid.push_back(std::move(*below));
        grew = true;
      }
      if (auto above = tryGrowRow(grid.front(), Top))
      {
        grid.push_front(std::move(*above));
        grew = true;
      }
    }

    return grid;
  }

  // The tile's 3x3 grid rotated by rot, so that its corner k is the tile's corner
  // (k + rot) % 4.
  std::array<BezierPatch::Point, 9> rotatedGrid(const PlacedTile& placed) const
  {
    // the boundary of the 3x3 grid in corner order, starting at c0
    static constexpr auto ring = std::array<size_t, 8>{
      gridIndex(0, 0),
      gridIndex(0, 1),
      gridIndex(0, 2),
      gridIndex(1, 2),
      gridIndex(2, 2),
      gridIndex(2, 1),
      gridIndex(2, 0),
      gridIndex(1, 0),
    };

    const auto& grid = m_tiles[placed.tileIndex].grid;
    auto result = std::array<BezierPatch::Point, 9>{};
    for (size_t i = 0; i < 8; ++i)
    {
      result[ring[i]] = grid[ring[(i + 2 * placed.rot) % 8]];
    }
    result[gridIndex(1, 1)] = grid[gridIndex(1, 1)];
    return result;
  }

  /*
   * Writes every tile's 3x3 grid into the patch. Control points shared by neighboring
   * tiles have identical positions (the corners are welded), but their UVs may differ if
   * the tiles came from different faces. Such UVs are averaged unless they are further
   * than UvAverageDistance from the first tile's UV, which happens where a texture wraps
   * around (e.g. 0 <-> 1), so that the wrap does not get smeared.
   */
  BezierPatch emitPatch(const Grid& grid) const
  {
    const auto rowCount = grid.size();
    const auto colCount = grid.front().size();
    const auto pointRowCount = 2 * rowCount + 1;
    const auto pointColumnCount = 2 * colCount + 1;

    auto points = std::vector<BezierPatch::Point>(pointRowCount * pointColumnCount);
    auto firstUvs = std::vector<vm::vec2d>(points.size());
    auto uvSums = std::vector<vm::vec2d>(points.size());
    auto uvCounts = std::vector<size_t>(points.size(), 0);

    for (size_t r = 0; r < rowCount; ++r)
    {
      for (size_t c = 0; c < colCount; ++c)
      {
        const auto tileGrid = rotatedGrid(grid[r][c]);
        for (size_t i = 0; i < 3; ++i)
        {
          for (size_t j = 0; j < 3; ++j)
          {
            const auto index = (2 * r + i) * pointColumnCount + (2 * c + j);
            const auto& point = tileGrid[gridIndex(i, j)];
            const auto uv = vm::vec2d{point[3], point[4]} - grid[r][c].uvShift;

            if (uvCounts[index] == 0)
            {
              points[index] = point;
              firstUvs[index] = uv;
              uvSums[index] = uv;
              uvCounts[index] = 1;
            }
            else if (vm::length(uv - firstUvs[index]) <= UvAverageDistance)
            {
              uvSums[index] = uvSums[index] + uv;
              ++uvCounts[index];
            }
          }
        }
      }
    }

    for (size_t index = 0; index < points.size(); ++index)
    {
      const auto uv = uvSums[index] * (1.0 / double(uvCounts[index]));
      points[index][3] = uv.x();
      points[index][4] = uv.y();
    }

    return BezierPatch{
      pointRowCount,
      pointColumnCount,
      std::move(points),
      m_tiles[grid.front().front().tileIndex].materialName};
  }
};

} // namespace

std::vector<BezierPatch> convertAndMergeBrushesToPatches(
  const std::vector<const Brush*>& brushes, const ConvertAndMergeOptions& options)
{
  auto outerPolygons = extractOuterSurface(brushes);
  auto mergedPolygons = mergeCoplanarPolygons(std::move(outerPolygons));
  const auto tiles = createTiles(std::move(mergedPolygons));
  return GridWelder{tiles, options.creaseAngleDegrees}.weld();
}

} // namespace tb::mdl

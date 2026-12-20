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

#include "mdl/PolygonDecomposition.h"

#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"

#include "vm/scalar.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <ranges>
#include <variant>

namespace tb::mdl
{
namespace
{

constexpr double DuplicateEps = 1e-4;
constexpr double CollinearCosEps = 1e-6;
constexpr double ConvexTurnEps = 1e-6;
constexpr double MinPolygonArea = 0.25;
constexpr double SegmentTouchEps = 1e-5;

double cross2(const vm::vec2d& a, const vm::vec2d& b)
{
  return a.x() * b.y() - a.y() * b.x();
}

double signedArea2D(const std::vector<vm::vec2d>& poly)
{
  if (poly.size() < 3u)
  {
    return 0.0;
  }
  double sum = 0.0;
  const size_t n = poly.size();
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1u) % n];
    sum += a.x() * b.y() - b.x() * a.y();
  }
  return sum * 0.5;
}

bool pointOnSegment2D(
  const vm::vec2d& a, const vm::vec2d& b, const vm::vec2d& pt, const double eps)
{
  const auto ab = b - a;
  const double lenSq = vm::squared_length(ab);
  if (lenSq <= eps * eps)
  {
    return vm::distance(a, pt) <= eps;
  }
  const double t = std::clamp(vm::dot(pt - a, ab) / lenSq, 0.0, 1.0);
  const auto proj = a + ab * t;
  return vm::distance(proj, pt) <= eps;
}

bool segmentsIntersect2D(
  const vm::vec2d& a, const vm::vec2d& b, const vm::vec2d& c, const vm::vec2d& d)
{
  const double minAx = std::min(a.x(), b.x()) - SegmentTouchEps;
  const double maxAx = std::max(a.x(), b.x()) + SegmentTouchEps;
  const double minAy = std::min(a.y(), b.y()) - SegmentTouchEps;
  const double maxAy = std::max(a.y(), b.y()) + SegmentTouchEps;
  const double minCx = std::min(c.x(), d.x()) - SegmentTouchEps;
  const double maxCx = std::max(c.x(), d.x()) + SegmentTouchEps;
  const double minCy = std::min(c.y(), d.y()) - SegmentTouchEps;
  const double maxCy = std::max(c.y(), d.y()) + SegmentTouchEps;

  if (maxAx < minCx || maxCx < minAx || maxAy < minCy || maxCy < minAy)
  {
    return false;
  }

  if (
    pointOnSegment2D(a, b, c, SegmentTouchEps)
    || pointOnSegment2D(a, b, d, SegmentTouchEps)
    || pointOnSegment2D(c, d, a, SegmentTouchEps)
    || pointOnSegment2D(c, d, b, SegmentTouchEps))
  {
    return true;
  }

  const auto ab = b - a;
  const auto cd = d - c;
  const double o1 = cross2(ab, c - a);
  const double o2 = cross2(ab, d - a);
  const double o3 = cross2(cd, a - c);
  const double o4 = cross2(cd, b - c);

  return ((o1 > 0.0 && o2 < 0.0) || (o1 < 0.0 && o2 > 0.0))
         && ((o3 > 0.0 && o4 < 0.0) || (o3 < 0.0 && o4 > 0.0));
}

std::vector<vm::vec2d> cleanPolygon2D(const std::vector<vm::vec2d>& raw)
{
  std::vector<vm::vec2d> poly;
  poly.reserve(raw.size());
  for (const auto& p : raw)
  {
    if (poly.empty() || vm::distance(poly.back(), p) > DuplicateEps)
    {
      poly.push_back(p);
    }
  }
  while (poly.size() > 1u && vm::distance(poly.front(), poly.back()) <= DuplicateEps)
  {
    poly.pop_back();
  }

  bool changed = true;
  while (changed && poly.size() >= 3u)
  {
    changed = false;
    const size_t n = poly.size();
    for (size_t i = 0u; i < n; ++i)
    {
      const auto& prev = poly[(i + n - 1u) % n];
      const auto& curr = poly[i];
      const auto& next = poly[(i + 1u) % n];
      const auto e1 = curr - prev;
      const auto e2 = next - curr;
      const double len1 = vm::length(e1);
      const double len2 = vm::length(e2);
      if (len1 <= DuplicateEps || len2 <= DuplicateEps)
      {
        poly.erase(poly.begin() + static_cast<std::ptrdiff_t>(i));
        changed = true;
        break;
      }
      if (
        std::abs(cross2(e1, e2)) <= CollinearCosEps * len1 * len2
        && vm::dot(e1, e2) > 0.0)
      {
        poly.erase(poly.begin() + static_cast<std::ptrdiff_t>(i));
        changed = true;
        break;
      }
    }
  }

  return poly;
}

bool isConvexCCW2D(const std::vector<vm::vec2d>& poly)
{
  const size_t n = poly.size();
  if (n < 3u)
  {
    return false;
  }
  if (signedArea2D(poly) <= 1e-6)
  {
    return false;
  }
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& prev = poly[(i + n - 1u) % n];
    const auto& curr = poly[i];
    const auto& next = poly[(i + 1u) % n];
    const auto e1 = curr - prev;
    const auto e2 = next - curr;
    const double len1 = vm::length(e1);
    const double len2 = vm::length(e2);
    if (len1 <= DuplicateEps || len2 <= DuplicateEps)
    {
      return false;
    }
    if (cross2(e1, e2) < -ConvexTurnEps * len1 * len2)
    {
      return false;
    }
  }
  return true;
}

bool pointInTriangleCCW2D(
  const vm::vec2d& p,
  const vm::vec2d& a,
  const vm::vec2d& b,
  const vm::vec2d& c,
  const double eps)
{
  const double c1 = cross2(b - a, p - a);
  const double c2 = cross2(c - b, p - b);
  const double c3 = cross2(a - c, p - c);
  return c1 >= -eps && c2 >= -eps && c3 >= -eps;
}

std::optional<std::vector<std::vector<vm::vec2d>>> earClipTriangulateCCW(
  const std::vector<vm::vec2d>& poly)
{
  const size_t n = poly.size();
  if (n < 3u)
  {
    return std::nullopt;
  }

  std::vector<size_t> ring(n);
  for (size_t i = 0u; i < n; ++i)
  {
    ring[i] = i;
  }

  std::vector<std::vector<vm::vec2d>> triangles;
  triangles.reserve(n - 2u);

  const size_t maxIterations = n * n + 16u;
  size_t iterations = 0u;

  while (ring.size() > 3u && iterations < maxIterations)
  {
    ++iterations;
    const size_t m = ring.size();

    auto findBestEar = [&](const double turnTol, const double containEps)
      -> std::optional<size_t> {
      std::optional<size_t> bestPos;
      double bestScore = -std::numeric_limits<double>::max();

      for (size_t i = 0u; i < m; ++i)
      {
        const size_t iPrev = ring[(i + m - 1u) % m];
        const size_t iCurr = ring[i];
        const size_t iNext = ring[(i + 1u) % m];
        const auto& a = poly[iPrev];
        const auto& b = poly[iCurr];
        const auto& c = poly[iNext];

        const double area2 = cross2(b - a, c - b);
        if (area2 <= turnTol)
        {
          continue;
        }

        bool containsOther = false;
        for (size_t k = 0u; k < m; ++k)
        {
          const size_t idx = ring[k];
          if (idx == iPrev || idx == iCurr || idx == iNext)
          {
            continue;
          }
          if (pointInTriangleCCW2D(poly[idx], a, b, c, containEps))
          {
            containsOther = true;
            break;
          }
        }
        if (containsOther)
        {
          continue;
        }

        const double denom = vm::squared_length(b - a) + vm::squared_length(c - b)
                             + vm::squared_length(a - c);
        const double score = denom > 1e-12 ? (area2 / denom) : 0.0;
        if (score > bestScore)
        {
          bestScore = score;
          bestPos = i;
        }
      }
      return bestPos;
    };

    auto earPos = findBestEar(1e-7, 1e-7);
    if (!earPos)
    {
      earPos = findBestEar(1e-12, 1e-9);
    }
    if (!earPos)
    {
      return std::nullopt;
    }

    const size_t pos = *earPos;
    const auto& a = poly[ring[(pos + m - 1u) % m]];
    const auto& b = poly[ring[pos]];
    const auto& c = poly[ring[(pos + 1u) % m]];
    std::vector<vm::vec2d> tri{a, b, c};
    if (signedArea2D(tri) > 1e-6)
    {
      triangles.push_back(std::move(tri));
    }
    ring.erase(ring.begin() + static_cast<std::ptrdiff_t>(pos));
  }

  if (ring.size() != 3u)
  {
    return std::nullopt;
  }

  std::vector<vm::vec2d> lastTri{poly[ring[0]], poly[ring[1]], poly[ring[2]]};
  if (signedArea2D(lastTri) > 1e-6)
  {
    triangles.push_back(std::move(lastTri));
  }

  if (triangles.empty())
  {
    return std::nullopt;
  }
  return triangles;
}

std::optional<std::vector<vm::vec2d>> tryMergeConvexParts(
  const std::vector<vm::vec2d>& polyA, const std::vector<vm::vec2d>& polyB)
{
  const size_t nA = polyA.size();
  const size_t nB = polyB.size();
  for (size_t i = 0u; i < nA; ++i)
  {
    const auto& a0 = polyA[i];
    const auto& a1 = polyA[(i + 1u) % nA];
    for (size_t j = 0u; j < nB; ++j)
    {
      const auto& b0 = polyB[j];
      const auto& b1 = polyB[(j + 1u) % nB];
      // Opposite-direction shared edge: a0->a1 matches b1->b0
      if (
        vm::distance(a0, b1) <= DuplicateEps && vm::distance(a1, b0) <= DuplicateEps)
      {
        std::vector<vm::vec2d> merged;
        merged.reserve(nA + nB - 2u);

        // Walk polyA starting from a1 around to a0 (inclusive)
        for (size_t step = 0u; step < nA; ++step)
        {
          merged.push_back(polyA[(i + 1u + step) % nA]);
        }
        // Walk polyB excluding b1 (== a0) and b0 (== a1)
        for (size_t step = 2u; step < nB; ++step)
        {
          merged.push_back(polyB[(j + step) % nB]);
        }

        auto cleaned = cleanPolygon2D(merged);
        if (cleaned.size() >= 3u && isConvexCCW2D(cleaned))
        {
          return cleaned;
        }
      }
    }
  }
  return std::nullopt;
}

std::vector<std::vector<vm::vec2d>> hertelMehlhornMerge(
  std::vector<std::vector<vm::vec2d>> parts)
{
  bool mergedAny = true;
  while (mergedAny && parts.size() > 1u)
  {
    mergedAny = false;
    for (size_t i = 0u; i < parts.size() && !mergedAny; ++i)
    {
      for (size_t j = i + 1u; j < parts.size(); ++j)
      {
        if (auto combined = tryMergeConvexParts(parts[i], parts[j]))
        {
          parts[i] = std::move(*combined);
          parts.erase(parts.begin() + static_cast<std::ptrdiff_t>(j));
          mergedAny = true;
          break;
        }
      }
    }
  }
  return parts;
}

} // namespace

vm::vec2d PolygonPlaneFrame::to2D(const vm::vec3d& p) const
{
  const auto rel = p - origin;
  return vm::vec2d{vm::dot(rel, uAxis), vm::dot(rel, vAxis)};
}

vm::vec3d PolygonPlaneFrame::to3D(const vm::vec2d& q, const double normalOffset) const
{
  return origin + uAxis * q.x() + vAxis * q.y() + normal * normalOffset;
}

PolygonPlaneFrame makePolygonPlaneFrame(
  const vm::vec3d& origin, const vm::vec3d& normal)
{
  const vm::vec3d n =
    !vm::is_zero(normal, 1e-9) ? vm::normalize(normal) : vm::vec3d{0, 0, 1};
  const vm::vec3d ref =
    std::abs(n.z()) < 0.9 ? vm::vec3d{0, 0, 1} : vm::vec3d{1, 0, 0};
  const vm::vec3d uAxis = vm::normalize(vm::cross(ref, n));
  const vm::vec3d vAxis = vm::normalize(vm::cross(n, uAxis));
  return PolygonPlaneFrame{origin, n, uAxis, vAxis};
}

bool polygonSelfIntersects2D(const std::vector<vm::vec2d>& poly)
{
  const size_t n = poly.size();
  if (n < 3u)
  {
    return false;
  }

  // Non-adjacent duplicate vertices indicate a pinch / figure-8 self-intersection
  for (size_t i = 0u; i < n; ++i)
  {
    for (size_t j = i + 2u; j < n; ++j)
    {
      if (i == 0u && j == n - 1u)
      {
        continue;
      }
      if (vm::distance(poly[i], poly[j]) <= DuplicateEps)
      {
        return true;
      }
    }
  }

  // Adjacent 180-degree fold-back (overlapping consecutive edges)
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& prev = poly[(i + n - 1u) % n];
    const auto& curr = poly[i];
    const auto& next = poly[(i + 1u) % n];
    const auto e1 = curr - prev;
    const auto e2 = next - curr;
    const double len1 = vm::length(e1);
    const double len2 = vm::length(e2);
    if (
      len1 > DuplicateEps && len2 > DuplicateEps
      && std::abs(cross2(e1, e2)) <= CollinearCosEps * len1 * len2
      && vm::dot(e1, e2) < 0.0)
    {
      return true;
    }
  }

  // All non-adjacent edge pairs
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1u) % n];
    for (size_t j = i + 2u; j < n; ++j)
    {
      if (i == 0u && j == n - 1u)
      {
        continue;
      }
      const auto& c = poly[j];
      const auto& d = poly[(j + 1u) % n];
      if (segmentsIntersect2D(a, b, c, d))
      {
        return true;
      }
    }
  }

  return false;
}

bool pointInPolygon2D(const vm::vec2d& pt, const std::vector<vm::vec2d>& poly)
{
  const size_t n = poly.size();
  if (n < 3u)
  {
    return false;
  }

  bool inside = false;
  for (size_t i = 0u, j = n - 1u; i < n; j = i++)
  {
    const auto& pi = poly[i];
    const auto& pj = poly[j];
    if (pointOnSegment2D(pj, pi, pt, SegmentTouchEps))
    {
      return true;
    }
    const bool crossesY = (pi.y() > pt.y()) != (pj.y() > pt.y());
    if (crossesY)
    {
      const double xAtY =
        (pj.x() - pi.x()) * (pt.y() - pi.y()) / (pj.y() - pi.y()) + pi.x();
      if (pt.x() < xAtY)
      {
        inside = !inside;
      }
    }
  }
  return inside;
}

Result<CoplanarPolygonDecomposition> decomposeCoplanarPolygon(
  const std::vector<vm::vec3d>& vertices3D, const vm::vec3d& preferredNormal)
{
  if (vertices3D.size() < 3u)
  {
    return Error{"Polygon requires at least 3 vertices"};
  }

  vm::vec3d normal = preferredNormal;
  if (vm::is_zero(normal, 1e-6))
  {
    vm::vec3d newell{0, 0, 0};
    const size_t n = vertices3D.size();
    for (size_t i = 0u; i < n; ++i)
    {
      const auto& curr = vertices3D[i];
      const auto& next = vertices3D[(i + 1u) % n];
      newell[0] += (curr.y() - next.y()) * (curr.z() + next.z());
      newell[1] += (curr.z() - next.z()) * (curr.x() + next.x());
      newell[2] += (curr.x() - next.x()) * (curr.y() + next.y());
    }
    if (vm::is_zero(newell, 1e-9))
    {
      return Error{"Polygon is degenerate"};
    }
    normal = vm::normalize(newell);
  }
  else
  {
    normal = vm::normalize(normal);
  }

  vm::vec3d centroid{0, 0, 0};
  for (const auto& v : vertices3D)
  {
    centroid = centroid + v;
  }
  centroid = centroid / static_cast<double>(vertices3D.size());

  const auto frame = makePolygonPlaneFrame(centroid, normal);

  std::vector<vm::vec2d> raw2D;
  raw2D.reserve(vertices3D.size());
  for (const auto& v : vertices3D)
  {
    raw2D.push_back(frame.to2D(v));
  }

  auto outer2D = cleanPolygon2D(raw2D);
  if (outer2D.size() < 3u)
  {
    return Error{"Polygon has fewer than 3 distinct non-collinear vertices"};
  }

  const double area = signedArea2D(outer2D);
  if (std::abs(area) < MinPolygonArea)
  {
    return Error{"Polygon area is too small"};
  }
  if (area < 0.0)
  {
    std::ranges::reverse(outer2D);
  }

  if (polygonSelfIntersects2D(outer2D))
  {
    return Error{"Polygon is self-intersecting"};
  }

  if (isConvexCCW2D(outer2D))
  {
    CoplanarPolygonDecomposition result;
    result.frame = frame;
    result.outer2D = outer2D;
    result.convexParts2D = {outer2D};
    result.isConvex = true;
    return result;
  }

  auto triangles = earClipTriangulateCCW(outer2D);
  if (!triangles)
  {
    return Error{"Could not triangulate polygon"};
  }

  auto merged = hertelMehlhornMerge(std::move(*triangles));
  if (merged.empty())
  {
    return Error{"Could not triangulate polygon"};
  }

  CoplanarPolygonDecomposition result;
  result.frame = frame;
  result.outer2D = std::move(outer2D);
  result.convexParts2D = std::move(merged);
  result.isConvex = (result.convexParts2D.size() == 1u);
  return result;
}

Result<std::vector<Brush>> extrudePolygonToBrushes(
  const CoplanarPolygonDecomposition& decomp,
  const double depthMin,
  const double depthMax,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  const std::string& materialName,
  const UvAttributes& defaultUvAttribs,
  const SurfaceAttributes& defaultSurfaceAttribs)
{
  if (decomp.convexParts2D.empty())
  {
    return Error{"Polygon decomposition has no convex parts"};
  }
  if (std::abs(depthMax - depthMin) < 1e-3)
  {
    return Error{"Extrusion depth is too small"};
  }

  const double dMin = std::min(depthMin, depthMax);
  const double dMax = std::max(depthMin, depthMax);

  const BrushBuilder builder{
    mapFormat, worldBounds, defaultUvAttribs, defaultSurfaceAttribs};

  std::vector<Brush> brushes;
  brushes.reserve(decomp.convexParts2D.size());

  for (const auto& part : decomp.convexParts2D)
  {
    if (part.size() < 3u)
    {
      return Error{"Convex polygon part has fewer than 3 vertices"};
    }
    std::vector<vm::vec3d> pts;
    pts.reserve(part.size() * 2u);
    for (const auto& q : part)
    {
      pts.push_back(decomp.frame.to3D(q, dMin));
      pts.push_back(decomp.frame.to3D(q, dMax));
    }
    auto res = builder.createBrush(pts, materialName);
    if (!res.is_success())
    {
      return std::get<Error>(res.error());
    }
    auto brush = std::move(res.value());
    for (auto& face : brush.faces())
    {
      face.unsetMaterial();
    }
    brushes.push_back(std::move(brush));
  }

  return brushes;
}

} // namespace tb::mdl

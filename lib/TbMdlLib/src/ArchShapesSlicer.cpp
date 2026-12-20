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

#include "ArchShapes_local.h"

#include "vm/bbox.h"
#include "vm/constants.h"
#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace tb::mdl
{
using namespace arch_detail;

namespace
{

enum class End
{
  Vertex,
  Free,
  Fixed,
};

struct Rung
{
  vm::vec2d inner;
  vm::vec2d outer;
  End innerEnd;
  End outerEnd;
};

std::vector<Rung> makeRungs(
  const AngledChain& inner, const AngledChain& outer, const vm::vec2d& center)
{
  auto rungs = std::vector<Rung>{};

  if (inner.points.size() == 1)
  {
    for (const auto& o : outer.points)
    {
      rungs.push_back({inner.points.front(), o, End::Vertex, End::Vertex});
    }
    return rungs;
  }

  const auto nI = inner.points.size();
  const auto nO = outer.points.size();
  size_t i = 0;
  size_t o = 0;
  while (i < nI && o < nO)
  {
    const auto ai = inner.angles[i];
    const auto ao = outer.angles[o];
    if (
      std::abs(ai - ao) <= AngleEpsilon || (i == 0 && o == 0)
      || (i == nI - 1 && o == nO - 1))
    {
      rungs.push_back({inner.points[i], outer.points[o], End::Vertex, End::Vertex});
      ++i;
      ++o;
    }
    else if (ai > ao)
    {
      rungs.push_back(
        {inner.points[i],
         rayHit(center, ai, outer.points[o - 1], outer.points[o]),
         End::Vertex,
         End::Free});
      ++i;
    }
    else
    {
      rungs.push_back(
        {rayHit(center, ao, inner.points[i - 1], inner.points[i]),
         outer.points[o],
         End::Free,
         End::Vertex});
      ++o;
    }
  }
  return rungs;
}

std::vector<Rung> tidyRungs(
  std::vector<Rung> rungs, const vm::vec2d& center, const bool keepOuterOnRay = false)
{
  const auto collapse = [&](Rung& r) {
    const auto d = distance2(r.inner, r.outer);
    if (d < 1e-9)
    {
      r.inner = r.outer;
      r.innerEnd = End::Vertex;
      r.outerEnd = End::Vertex;
    }
    else if (d < MinEdge || vm::length(r.inner - center) > vm::length(r.outer - center))
    {
      r.inner = r.outer;
      r.innerEnd = End::Fixed;
      r.outerEnd = End::Fixed;
    }
  };

  const auto join = [](vm::vec2d& pPos, End& pEnd, vm::vec2d& rPos, End& rEnd) {
    if (rEnd == End::Free && pEnd != End::Fixed)
    {
      rPos = pPos;
      rEnd = pEnd;
      return true;
    }
    if (pEnd == End::Free && rEnd == End::Vertex)
    {
      pPos = rPos;
      pEnd = rEnd;
      return true;
    }
    return false;
  };

  for (auto& r : rungs)
  {
    collapse(r);
  }

  auto result = std::vector<Rung>{};
  for (auto r : rungs)
  {
    if (result.empty())
    {
      result.push_back(r);
      continue;
    }

    auto& p = result.back();
    const auto closeInner = distance2(p.inner, r.inner) < MinEdge;
    const auto closeOuter = distance2(p.outer, r.outer) < MinEdge;
    const auto joinedInner =
      closeInner && join(p.inner, p.innerEnd, r.inner, r.innerEnd);
    const auto joinedOuter =
      (!keepOuterOnRay || joinedInner) && closeOuter
      && join(p.outer, p.outerEnd, r.outer, r.outerEnd);

    if (joinedInner && joinedOuter)
    {
      continue;
    }
    result.push_back(r);
  }

  for (auto& r : result)
  {
    collapse(r);
  }
  return result;
}

double signedArea(const Polygon& polygon)
{
  auto area = 0.0;
  for (size_t i = 0; i < polygon.size(); ++i)
  {
    area += cross2(polygon[i], polygon[(i + 1) % polygon.size()]);
  }
  return area / 2.0;
}

double triangleArea(const vm::vec2d& a, const vm::vec2d& b, const vm::vec2d& c)
{
  return std::abs(cross2(b - a, c - a)) / 2.0;
}

Polygon cleanPolygon(Polygon polygon)
{
  auto changed = true;
  while (changed && polygon.size() >= 3)
  {
    changed = false;
    for (size_t i = 0; i < polygon.size() && polygon.size() >= 3; ++i)
    {
      const auto n = polygon.size();
      const auto& prev = polygon[(i + n - 1) % n];
      const auto& cur = polygon[i];
      const auto& next = polygon[(i + 1) % n];
      const auto e1 = cur - prev;
      const auto e2 = next - cur;
      const auto l1 = vm::length(e1);
      const auto l2 = vm::length(e2);
      if (l1 < 1e-9 || l2 < 1e-9 || std::abs(cross2(e1, e2)) <= 1e-9 * l1 * l2)
      {
        polygon.erase(polygon.begin() + std::ptrdiff_t(i));
        changed = true;
        break;
      }
    }
  }
  if (polygon.size() < 3)
  {
    return {};
  }
  return polygon;
}

bool isConvex(const Polygon& polygon)
{
  const auto n = polygon.size();
  for (size_t i = 0; i < n; ++i)
  {
    const auto e1 = polygon[(i + 1) % n] - polygon[i];
    const auto e2 = polygon[(i + 2) % n] - polygon[(i + 1) % n];
    if (cross2(e1, e2) < -1e-9 * vm::length(e1) * vm::length(e2))
    {
      return false;
    }
  }
  return true;
}

double minEdgeLength(const Polygon& polygon)
{
  auto result = std::numeric_limits<double>::max();
  for (size_t i = 0; i < polygon.size(); ++i)
  {
    result = std::min(result, distance2(polygon[i], polygon[(i + 1) % polygon.size()]));
  }
  return result;
}

double polygonThickness(const Polygon& polygon)
{
  auto result = std::numeric_limits<double>::max();
  const auto n = polygon.size();
  for (size_t i = 0; i < n; ++i)
  {
    const auto& a = polygon[i];
    const auto edge = polygon[(i + 1) % n] - a;
    const auto length = vm::length(edge);
    if (length < 1e-12)
    {
      continue;
    }
    auto width = 0.0;
    for (const auto& p : polygon)
    {
      width = std::max(width, std::abs(cross2(edge, p - a)) / length);
    }
    result = std::min(result, width);
  }
  return result;
}

std::optional<Polygon> mergeConvex(const Polygon& a, const Polygon& b)
{
  const auto na = a.size();
  const auto nb = b.size();
  for (size_t i = 0; i < na; ++i)
  {
    const auto& u = a[i];
    const auto& v = a[(i + 1) % na];
    for (size_t j = 0; j < nb; ++j)
    {
      if (b[j] == v && b[(j + 1) % nb] == u)
      {
        auto merged = Polygon{};
        for (size_t k = 0; k < na; ++k)
        {
          merged.push_back(a[(i + 1 + k) % na]);
        }
        for (size_t k = 2; k < nb; ++k)
        {
          merged.push_back(b[(j + k) % nb]);
        }
        merged = cleanPolygon(std::move(merged));
        if (merged.size() >= 3 && isConvex(merged) && signedArea(merged) > 0.0)
        {
          return merged;
        }
        return std::nullopt;
      }
    }
  }
  return std::nullopt;
}

Polygon removeShortEdges(Polygon polygon)
{
  polygon = cleanPolygon(std::move(polygon));
  while (polygon.size() >= 3)
  {
    const auto n = polygon.size();
    auto shortest = std::numeric_limits<double>::max();
    auto shortestIndex = size_t{0};
    for (size_t i = 0; i < n; ++i)
    {
      const auto length = distance2(polygon[i], polygon[(i + 1) % n]);
      if (length < shortest)
      {
        shortest = length;
        shortestIndex = i;
      }
    }
    if (shortest >= MinEdge - 1e-9)
    {
      break;
    }

    const auto i = shortestIndex;
    const auto j = (i + 1) % n;
    const auto lossI = triangleArea(polygon[(i + n - 1) % n], polygon[i], polygon[j]);
    const auto lossJ = triangleArea(polygon[i], polygon[j], polygon[(j + 1) % n]);
    polygon.erase(polygon.begin() + std::ptrdiff_t(lossI <= lossJ ? i : j));
    polygon = cleanPolygon(std::move(polygon));
  }
  return polygon;
}

} // namespace

namespace arch_detail
{

// Drops the points that lie closer than half a unit to the point before them. The ends
// and the given protected point are kept and win over a neighbour that is not protected.
AngledChain cleanChain(
  const AngledChain& chain, const std::optional<vm::vec2d> protectedPoint)
{
  const auto n = chain.points.size();
  if (n < 2)
  {
    return chain;
  }

  auto result = AngledChain{};
  auto keptProtected = std::vector<bool>{};
  for (size_t i = 0; i < n; ++i)
  {
    const auto& p = chain.points[i];
    const auto isProtected = i == 0 || i == n - 1 || protectedPoint == p;

    if (!result.points.empty() && distance2(result.points.back(), p) < MinEdge)
    {
      if (!isProtected)
      {
        continue;
      }
      while (!result.points.empty() && !keptProtected.back()
             && distance2(result.points.back(), p) < MinEdge)
      {
        result.points.pop_back();
        result.angles.pop_back();
        keptProtected.pop_back();
      }
    }

    result.points.push_back(p);
    result.angles.push_back(chain.angles[i]);
    keptProtected.push_back(isProtected);
  }
  return result;
}

// Measures the angles of an arch chain about the middle of its springing line, keeping
// only points whose angle falls strictly (a guard against curves that turn back).
AngledChain angledArchChain(const Chain& chain, const vm::vec2d& center)
{
  auto result = AngledChain{};
  const auto n = chain.size();
  for (size_t i = 0; i < n; ++i)
  {
    const auto& p = chain[i];
    const auto angle =
      i == 0       ? Pi
      : i == n - 1 ? 0.0
                   : std::atan2(std::max(0.0, p.y() - center.y()), p.x() - center.x());

    if (i > 0 && i < n - 1)
    {
      if (angle >= result.angles.back() - AngleEpsilon || angle <= AngleEpsilon)
      {
        continue;
      }
    }
    result.points.push_back(p);
    result.angles.push_back(angle);
  }
  return result;
}

AngledChain pointChain(const vm::vec2d& point)
{
  return AngledChain{{point}, {0.0}};
}

// The point where the ray from center at the given angle meets the segment a-b.
vm::vec2d rayHit(
  const vm::vec2d& center, const double angle, const vm::vec2d& a, const vm::vec2d& b)
{
  const auto dir = vm::vec2d{std::cos(angle), std::sin(angle)};
  const auto den = cross2(dir, b - a);
  if (std::abs(den) < 1e-15)
  {
    return a;
  }
  const auto s = std::clamp(-cross2(dir, a - center) / den, 0.0, 1.0);
  return a + (b - a) * s;
}

vm::vec2d evalChainAtAngle(
  const AngledChain& chain, const vm::vec2d& center, const double angle)
{
  if (chain.points.size() == 1)
  {
    return chain.points.front();
  }
  if (angle >= chain.angles.front() - AngleEpsilon)
  {
    return chain.points.front();
  }
  if (angle <= chain.angles.back() + AngleEpsilon)
  {
    return chain.points.back();
  }
  for (size_t k = 0; k + 1 < chain.points.size(); ++k)
  {
    if (std::abs(chain.angles[k] - angle) <= AngleEpsilon)
    {
      return chain.points[k];
    }
    if (chain.angles[k] > angle && angle > chain.angles[k + 1])
    {
      return rayHit(center, angle, chain.points[k], chain.points[k + 1]);
    }
  }
  return chain.points.back();
}

// Extracts the sub-chain covering [aStart, aEnd] (with aStart > aEnd).
AngledChain sliceAngledChain(
  const AngledChain& chain,
  const vm::vec2d& center,
  const double aStart,
  const double aEnd)
{
  if (chain.points.size() == 1)
  {
    return chain;
  }

  auto result = AngledChain{};
  result.points.push_back(evalChainAtAngle(chain, center, aStart));
  result.angles.push_back(aStart);

  for (size_t k = 0; k < chain.points.size(); ++k)
  {
    if (chain.angles[k] < aStart - AngleEpsilon && chain.angles[k] > aEnd + AngleEpsilon)
    {
      result.points.push_back(chain.points[k]);
      result.angles.push_back(chain.angles[k]);
    }
  }

  result.points.push_back(evalChainAtAngle(chain, center, aEnd));
  result.angles.push_back(aEnd);
  return cleanChain(result);
}

std::optional<Polygon> finalizeSinglePiece(Polygon piece, size_t& dropped)
{
  if (signedArea(piece) < 0.0)
  {
    std::reverse(piece.begin(), piece.end());
  }
  piece = cleanPolygon(std::move(piece));
  if (piece.size() < 3)
  {
    return std::nullopt;
  }
  piece = removeShortEdges(std::move(piece));
  if (
    piece.size() < 3 || !isConvex(piece) || signedArea(piece) <= 0.0
    || polygonThickness(piece) < MinEdge)
  {
    ++dropped;
    return std::nullopt;
  }
  return piece;
}

std::vector<Polygon> finishPieces(std::vector<Polygon> pieces, size_t& dropped)
{
  constexpr size_t MaxMergedVertices = 16;

  auto merged = std::vector<Polygon>{};
  for (size_t i = 0; i < pieces.size(); ++i)
  {
    auto& piece = pieces[i];
    if (!merged.empty())
    {
      if (auto m = mergeConvex(merged.back(), piece))
      {
        const auto isolatedSliver =
          polygonThickness(piece) < MinEdge
          && (i + 1 == pieces.size() || !mergeConvex(piece, pieces[i + 1]));
        if (
          m->size() <= MaxMergedVertices || polygonThickness(merged.back()) < MinEdge
          || isolatedSliver)
        {
          merged.back() = std::move(*m);
          continue;
        }
      }
    }
    merged.push_back(std::move(piece));
  }

  auto result = std::vector<Polygon>{};
  for (auto& piece : merged)
  {
    piece = cleanPolygon(std::move(piece));
    if (piece.size() < 3)
    {
      continue;
    }
    piece = removeShortEdges(std::move(piece));
    if (piece.size() < 3 || signedArea(piece) <= 0.0 || polygonThickness(piece) < MinEdge)
    {
      ++dropped;
      continue;
    }
    result.push_back(std::move(piece));
  }
  return result;
}

Polygon simplifyForBrush(Polygon polygon, const double depth)
{
  if (polygon.size() < 3)
  {
    return {};
  }
  if (signedArea(polygon) < 0.0)
  {
    std::reverse(polygon.begin(), polygon.end());
  }

  auto bounds = vm::bbox2d{polygon.front(), polygon.front()};
  for (const auto& p : polygon)
  {
    bounds = vm::merge(bounds, p);
  }
  const auto maxExtent = std::max({bounds.size().x(), bounds.size().y(), depth});
  const auto hullTol =
    std::max(vm::constants<double>::point_status_epsilon(), maxExtent / 100000.0);
  const auto chordTol = 4.0 * hullTol;
  const auto thinTol = std::max(MinEdge, 1.5 * hullTol);

  if (depth < thinTol - 1e-9)
  {
    return {};
  }

  constexpr double ShallowTurnCos = 0.7071067811865475;

  for (auto changed = true; changed && polygon.size() >= 3;)
  {
    changed = false;

    while (polygon.size() >= 3)
    {
      const auto n = polygon.size();
      auto minDist = std::numeric_limits<double>::max();
      auto minIndex = size_t{0};
      auto found = false;

      for (size_t i = 0; i < n; ++i)
      {
        const auto& prev = polygon[(i + n - 1) % n];
        const auto& cur = polygon[i];
        const auto& next = polygon[(i + 1) % n];
        const auto e1 = cur - prev;
        const auto e2 = next - cur;
        const auto l1 = vm::length(e1);
        const auto l2 = vm::length(e2);
        const auto chord = next - prev;
        const auto base = vm::length(chord);

        if (
          l1 < 1e-9 || l2 < 1e-9 || base < 1e-9
          || std::abs(cross2(e1, e2)) <= 1e-9 * l1 * l2)
        {
          minDist = 0.0;
          minIndex = i;
          found = true;
          break;
        }

        const auto dot12 = vm::dot(e1, e2);
        if (n <= 3 || dot12 <= 0.0)
        {
          continue;
        }

        const auto dist = std::abs(cross2(chord, cur - prev)) / base;
        const auto cornerTol = dot12 > ShallowTurnCos * l1 * l2 ? chordTol : hullTol;
        if (dist >= cornerTol)
        {
          continue;
        }

        auto otherSide = 0.0;
        for (size_t k = 0; k < n; ++k)
        {
          if (k != i)
          {
            otherSide = std::max(otherSide, cross2(chord, polygon[k] - prev) / base);
          }
        }
        if (dist < 0.5 * otherSide && dist < minDist)
        {
          minDist = dist;
          minIndex = i;
          found = true;
        }
      }

      if (!found)
      {
        break;
      }
      polygon.erase(polygon.begin() + std::ptrdiff_t(minIndex));
      changed = true;
    }

    if (polygon.size() >= 3 && minEdgeLength(polygon) < MinEdge - 1e-9)
    {
      const auto before = polygon.size();
      polygon = removeShortEdges(std::move(polygon));
      if (polygon.size() < before)
      {
        changed = true;
      }
    }
  }

  if (
    polygon.size() < 3 || signedArea(polygon) <= 0.0
    || minEdgeLength(polygon) < MinEdge - 1e-9 || polygonThickness(polygon) < thinTol)
  {
    return {};
  }
  return polygon;
}

std::vector<Polygon> radialPieces(
  const AngledChain& inner,
  const AngledChain& outer,
  const vm::vec2d& center,
  size_t& dropped,
  const bool keepOuterOnRay)
{
  if (outer.points.size() < 2 || inner.points.empty())
  {
    return {};
  }

  const auto rungs = tidyRungs(makeRungs(inner, outer, center), center, keepOuterOnRay);

  auto pieces = std::vector<Polygon>{};
  for (size_t k = 0; k + 1 < rungs.size(); ++k)
  {
    auto polygon = cleanPolygon(
      {rungs[k].inner, rungs[k + 1].inner, rungs[k + 1].outer, rungs[k].outer});
    if (polygon.size() < 3 || signedArea(polygon) <= 1e-9)
    {
      continue;
    }

    if (isConvex(polygon))
    {
      pieces.push_back(std::move(polygon));
      continue;
    }

    const auto n = polygon.size();
    for (size_t r = 0; r < n; ++r)
    {
      const auto e1 = polygon[r] - polygon[(r + n - 1) % n];
      const auto e2 = polygon[(r + 1) % n] - polygon[r];
      if (cross2(e1, e2) < 0.0)
      {
        for (size_t t = 1; t + 1 < n; ++t)
        {
          auto triangle =
            Polygon{polygon[r], polygon[(r + t) % n], polygon[(r + t + 1) % n]};
          if (signedArea(triangle) > 1e-9)
          {
            pieces.push_back(std::move(triangle));
          }
        }
        break;
      }
    }
  }

  return finishPieces(std::move(pieces), dropped);
}

Chain snapToBox(Chain chain, const vm::bbox2d& box)
{
  for (size_t i = 1; i + 1 < chain.size(); ++i)
  {
    auto p = chain[i];
    if (box.max.y() - p.y() < MinEdge)
    {
      p = withY(p, box.max.y());
    }
    if (p.x() - box.min.x() < MinEdge)
    {
      p = withX(p, box.min.x());
    }
    if (box.max.x() - p.x() < MinEdge)
    {
      p = withX(p, box.max.x());
    }
    chain[i] = p;
  }
  return chain;
}

Chain snapClosedToBox(Chain chain, const vm::bbox2d& box)
{
  for (auto& p : chain)
  {
    if (p.x() - box.min.x() < MinEdge)
    {
      p = withX(p, box.min.x());
    }
    else if (box.max.x() - p.x() < MinEdge)
    {
      p = withX(p, box.max.x());
    }
    if (p.y() - box.min.y() < MinEdge)
    {
      p = withY(p, box.min.y());
    }
    else if (box.max.y() - p.y() < MinEdge)
    {
      p = withY(p, box.max.y());
    }
  }
  return chain;
}

Chain boxChain(const vm::bbox2d& box)
{
  return {
    box.min,
    vm::vec2d{box.min.x(), box.max.y()},
    box.max,
    vm::vec2d{box.max.x(), box.min.y()},
  };
}

} // namespace arch_detail
} // namespace tb::mdl

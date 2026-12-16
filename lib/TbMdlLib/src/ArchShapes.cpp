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

#include "mdl/ArchShapes.h"

#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"

#include "kd/overload.h"

#include "vm/constants.h"
#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>
#include <optional>
#include <tuple>
#include <utility>
#include <variant>

namespace tb::mdl
{
namespace
{

/*
 * How the styled arches are built
 *
 * Every shape except the flared lintel is a band between two curves that are both
 * star-shaped about one centre point C: each ray from C meets each curve once. For an
 * arch C is the middle of the springing line and the curves run from the left foot
 * (angle pi) over the top to the right foot (angle 0); the moon gate is split into an
 * upper and a lower half about the centre of its circle. The band is cut along rays from
 * C through every vertex of both curves. Between two neighbouring rays each curve is a
 * single straight segment, so every piece is the intersection of a wedge with two
 * half-planes and therefore convex, and the pieces tile the band without overlapping.
 * Concave profiles (ogee reverse curves, cusps, horseshoe undercuts) need no special
 * case. Rung ends that would lie closer than half a unit are joined, neighbouring pieces
 * whose union is still convex are merged, and a piece that is still thinner than half a
 * unit is left out. The spandrel is the same construction between the outside of the
 * arch and the bounds.
 */

using Chain = std::vector<vm::vec2d>;
using Polygon = std::vector<vm::vec2d>;

constexpr double MinEdge = 0.5;
constexpr double Pi = vm::Cd::pi();
constexpr double AngleEpsilon = 1e-9;

double cross2(const vm::vec2d& a, const vm::vec2d& b)
{
  return a.x() * b.y() - a.y() * b.x();
}

double distance2(const vm::vec2d& a, const vm::vec2d& b)
{
  return vm::length(b - a);
}

double radians(const double degrees)
{
  return degrees * Pi / 180.0;
}

vm::vec2d polar(const vm::vec2d& center, const double radius, const double angle)
{
  return vm::vec2d{
    center.x() + radius * std::cos(angle), center.y() + radius * std::sin(angle)};
}

// Profiles are built for a half-width of 1 with the springing line at y = 0. An arc's
// segment count follows the side count per full turn; arcs longer than a unit circle's
// arc of the same angle get proportionally more segments.
size_t arcSegments(const double sweep, const double radius, const size_t perTurn)
{
  const auto turns = std::abs(sweep) * std::max(1.0, radius) / vm::Cd::two_pi();
  return std::max(size_t{1}, size_t(std::ceil(turns * double(perTurn) - 1e-6)));
}

void appendArc(
  Chain& chain,
  const vm::vec2d& center,
  const double radius,
  const double from,
  const double to,
  const size_t perTurn)
{
  const auto n = arcSegments(to - from, radius, perTurn);
  for (size_t i = 1; i <= n; ++i)
  {
    chain.push_back(polar(center, radius, from + (to - from) * double(i) / double(n)));
  }
}

vm::vec2d withX(const vm::vec2d& p, const double x)
{
  return vm::vec2d{x, p.y()};
}

vm::vec2d withY(const vm::vec2d& p, const double y)
{
  return vm::vec2d{p.x(), y};
}

/*
 * The left half of a two-centred arch, from its foot to the apex at x = 0. Each side is
 * an arc of radius R whose widest point lies at x = -1. R = 1 is a half circle, larger
 * radii give a pointed arch. The arc continues closingAngle below its widest point
 * (horseshoe).
 */
Chain pointedHalf(const double radius, const double closingAngle, const size_t perTurn)
{
  const auto center = vm::vec2d{radius - 1.0, radius * std::sin(closingAngle)};
  const auto footAngle = Pi + closingAngle;
  const auto apexAngle = std::acos(std::clamp(-(radius - 1.0) / radius, -1.0, 1.0));

  auto chain = Chain{withY(polar(center, radius, footAngle), 0.0)};
  appendArc(chain, center, radius, footAngle, apexAngle, perTurn);
  chain.back() = withX(chain.back(), 0.0);
  return chain;
}

// The largest closing angle that keeps the feet of a two-centred arch of the given
// radius a quarter of the half-width away from the middle.
double maxClosingAngle(const double radius)
{
  return std::acos(std::clamp((radius - 0.75) / radius, -1.0, 1.0));
}

/*
 * The left half of an ogee: a convex arc of radius r1 from the foot that turns
 * shoulderAngle, then a reverse (concave) arc of radius r2 that ends at the apex with a
 * vertical tangent, so that the two halves meet in a point. tipShare is the share of the
 * height taken by the reverse arc. swellAngle lets the lower arc continue below its
 * widest point, as in an onion arch.
 */
Chain ogeeHalf(
  const double swellAngle,
  const double shoulderAngle,
  const double tipShare,
  const size_t perTurn)
{
  const auto g = shoulderAngle;
  const auto sum = 1.0 / (1.0 - std::cos(g)); // r1 + r2, so that the tip lands on x = 0
  const auto sb = std::sin(swellAngle);
  const auto sg = std::sin(g);
  const auto r2 = tipShare * sum * (sb + sg) / (sg + tipShare * sb);
  const auto r1 = sum - r2;

  const auto c1 = vm::vec2d{-1.0 + r1, r1 * sb};
  const auto c2 = c1 + (r1 + r2) * vm::vec2d{-std::cos(g), std::sin(g)};

  auto chain = Chain{withY(polar(c1, r1, Pi + swellAngle), 0.0)};
  appendArc(chain, c1, r1, Pi + swellAngle, Pi - g, perTurn);
  appendArc(chain, c2, r2, -g, 0.0, perTurn);
  chain.back() = withX(chain.back(), 0.0);
  return chain;
}

double onionFootX(
  const double swellAngle, const double shoulderAngle, const double tipShare)
{
  return ogeeHalf(swellAngle, shoulderAngle, tipShare, 4).front().x();
}

/*
 * The left half of a four-centred (Tudor) arch: a tight haunch arc from the foot, then a
 * wide arc that meets the other half in a shallow point. flatness (0..1) turns the haunch
 * further towards horizontal and widens the upper arc, so higher flatness gives a flatter,
 * straighter crown.
 */
Chain tudorHalf(const double flatness, const size_t perTurn)
{
  const auto r1 = 0.45;
  const auto haunch = radians(60.0 + 28.0 * flatness);
  const auto c1 = vm::vec2d{-1.0 + r1, 0.0};
  const auto r2min = r1 + (1.0 - r1) / std::cos(haunch);
  const auto r2 = 1.5 * r2min;

  auto chain = Chain{vm::vec2d{-1.0, 0.0}};
  appendArc(chain, c1, r1, Pi, Pi - haunch, perTurn);

  const auto p = chain.back();
  const auto c2 = p - r2 * vm::vec2d{std::cos(Pi - haunch), std::sin(Pi - haunch)};
  const auto endAngle = std::acos(std::clamp(-c2.x() / r2, -1.0, 1.0));
  appendArc(chain, c2, r2, Pi - haunch, endAngle, perTurn);
  chain.back() = withX(chain.back(), 0.0);
  return chain;
}

// Stretches a unit half profile over the given half-width and height and mirrors it into
// a full chain from the left foot over the apex to the right foot.
Chain fitProfile(
  const Chain& half,
  const double cx,
  const double vMin,
  const double halfWidth,
  const double height)
{
  const auto h = half.back().y();
  const auto map = [&](const vm::vec2d& p, const double sign) {
    return vm::vec2d{cx + sign * halfWidth * p.x(), vMin + height * p.y() / h};
  };

  auto chain = Chain{};
  chain.reserve(half.size() * 2);
  for (const auto& p : half)
  {
    chain.push_back(map(p, 1.0));
  }
  chain.front() = withY(chain.front(), vMin);
  chain.back() = withX(chain.back(), cx);

  for (size_t i = half.size() - 1; i > 0; --i)
  {
    chain.push_back(map(half[i - 1], -1.0));
  }
  chain.back() = withY(chain.back(), vMin);
  return chain;
}

// A chain together with the angle of each of its points about the decomposition centre;
// the angles fall strictly from the first point to the last.
struct AngledChain
{
  Chain points;
  std::vector<double> angles;
};

// Drops the points that lie closer than half a unit to the point before them. The ends
// and the given protected point are kept and win over a neighbour that is not protected.
AngledChain cleanChain(
  const AngledChain& chain, const std::optional<vm::vec2d> protectedPoint = std::nullopt)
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
      // A protected point replaces the unprotected points it is too close to.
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

// Where a rung end lies: on a vertex of its curve, somewhere on one of its segments, or
// moved off the curve (which only ever shrinks the region).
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
    // Both chains start and end on the same rays.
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

// Keeps every inner rung end inside the outer curve and joins rung ends closer than half
// a unit, so that no piece gets an edge shorter than that. When keepOuterOnRay is set
// (spandrels), an outer end is not slid off its ray onto a neighbour whose inner end did
// not also join, so spandrel edges cannot cut into the arch.
std::vector<Rung> tidyRungs(
  std::vector<Rung> rungs, const vm::vec2d& center, const bool keepOuterOnRay = false)
{
  // A rung whose ends coincide lies on both curves. A rung whose ends are too close or
  // crossed is closed by moving its inner end onto its outer end, which only shrinks the
  // region.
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

  // Slides a free end along its segment onto a close neighbouring end on the same
  // curve. Two neighbouring ends on one curve share a segment unless one is a vertex,
  // which then is that segment's end.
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

// Removes repeated points and points that lie on the line through their neighbours.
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

// The smallest width of a convex polygon, measured across each of its edges.
double thickness(const Polygon& polygon)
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

// Joins two convex polygons that share an edge if their union is convex.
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

// Removes edges shorter than MinEdge by dropping whichever endpoint loses less area.
// Corners are only ever dropped, never moved, so the polygon stays convex and inside its
// original boundary.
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

// Merges neighbours where the result stays convex and leaves out slivers.
std::vector<Polygon> finishPieces(std::vector<Polygon> pieces, size_t& dropped)
{
  // Avoid merging an entire high-sided solid arch into one huge polygon: on wide thin
  // solid arches, Polyhedron3's cone faces across opposite feet fall within planeEpsilon
  // of adjacent foot vertices and drop them. Still allow merging slivers under MinEdge.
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
          thickness(piece) < MinEdge
          && (i + 1 == pieces.size() || !mergeConvex(piece, pieces[i + 1]));
        if (
          m->size() <= MaxMergedVertices || thickness(merged.back()) < MinEdge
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
    if (piece.size() < 3 || signedArea(piece) <= 0.0 || thickness(piece) < MinEdge)
    {
      ++dropped;
      continue;
    }
    result.push_back(std::move(piece));
  }
  return result;
}

// Drops shallow corners that lie nearer to their neighbours' chord than Polyhedron3's
// convex-hull plane tolerance can separate cleanly, while leaving real corners of thin
// pieces intact unless the piece itself is thinner than the hull's tolerance. Corners are
// only ever dropped, never moved, so a piece can only shrink and stays convex and inside
// its box.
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

  // Cosine of 45 degrees: obtuse corners turning less than 45 degrees (interior angle
  // above 135 degrees) count as shallow curve corners for the 4x chord tolerance.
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
    || minEdgeLength(polygon) < MinEdge - 1e-9 || thickness(polygon) < thinTol)
  {
    return {};
  }
  return polygon;
}

// Cuts the region between two curves that are star-shaped about center into convex
// pieces along rays from center (see the comment at the top of this file).
std::vector<Polygon> radialPieces(
  const AngledChain& inner,
  const AngledChain& outer,
  const vm::vec2d& center,
  size_t& dropped,
  const bool keepOuterOnRay = false)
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

    // Only joined rung ends that left the ray can bend a quad; split it at its reflex
    // corner into two triangles.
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

// Snaps the points of the outside of an arch that come within half a unit of the sides or
// the top of its box onto them, so that the spandrel gets no sliver there.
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

// Snaps points of a closed outer curve (moon gate) that come within half a unit of any
// side of its box onto that side, so that the spandrel gets no sliver or gap there.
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

// The arc-length parametrised point on a chain.
struct ChainWalker
{
  const Chain& chain;
  std::vector<double> lengths;

  explicit ChainWalker(const Chain& c)
    : chain{c}
  {
    lengths.push_back(0.0);
    for (size_t i = 1; i < chain.size(); ++i)
    {
      lengths.push_back(lengths.back() + distance2(chain[i - 1], chain[i]));
    }
  }

  double length() const { return lengths.back(); }

  vm::vec2d at(const double s) const
  {
    if (s <= 0.0)
    {
      return chain.front();
    }
    if (s >= length())
    {
      return chain.back();
    }
    const auto it = std::upper_bound(lengths.begin(), lengths.end(), s);
    const auto i = size_t(std::distance(lengths.begin(), it));
    const auto segment = lengths[i] - lengths[i - 1];
    const auto t = segment > 0.0 ? (s - lengths[i - 1]) / segment : 0.0;
    return chain[i - 1] + (chain[i] - chain[i - 1]) * t;
  }
};

/*
 * Cuts lobes into a smooth intrados: the curve is divided into lobes of equal length and
 * each point is moved towards the centre by the depth of a circular scallop, which is
 * zero in the middle of a lobe and depthShare of the half lobe length at the cusps
 * between lobes. Moving towards the centre keeps the curve star-shaped about it.
 */
Chain scallop(
  const Chain& base,
  const vm::vec2d& center,
  const size_t lobes,
  const double depthShare,
  const size_t perTurn)
{
  const auto walker = ChainWalker{base};
  const auto lobeLength = walker.length() / double(lobes);
  const auto half = lobeLength / 2.0;
  const auto depth = std::clamp(depthShare, 0.0, 1.0) * half;
  const auto segments =
    std::min(std::clamp(perTurn / 4, size_t{3}, size_t{16}), size_t(lobeLength / 1.5));

  if (lobes < 2 || depth < 1.0 || segments < 2)
  {
    return {};
  }

  const auto radius = (half * half + depth * depth) / (2.0 * depth);
  const auto maxAngle = std::asin(std::min(1.0, half / radius));

  auto chain = Chain{};
  for (size_t i = 0; i < lobes; ++i)
  {
    for (size_t j = i == 0 ? 0 : 1; j <= segments; ++j)
    {
      const auto angle = -maxAngle + 2.0 * maxAngle * double(j) / double(segments);
      const auto x = radius * std::sin(angle);
      const auto s = double(i) * lobeLength + half + x;
      const auto p = walker.at(s);
      const auto r = vm::length(center - p);
      const auto delta = std::clamp(radius - radius * std::cos(angle), 0.0, r - 1.0);
      chain.push_back(r > 0.0 ? p + (center - p) * (delta / r) : p);
    }
  }
  chain.front() = withY(chain.front(), center.y());
  chain.back() = withY(chain.back(), center.y());
  return chain;
}

struct BandProfile
{
  Chain half;                // the smooth unit half profile (also the extrados)
  size_t lobes = 0;          // lobes cut into the intrados, 0 for none
  double lobeDepthShare = 0; // depth of the cusps as a share of a half lobe
};

BandProfile bandProfile(const ArchProfile& profile, const size_t perTurn)
{
  const auto pointedRadius = 2.0 * std::clamp(profile.sharpness, 0.5, 4.0);
  const auto tipShare = std::clamp(profile.tipHeight, 10.0, 90.0) / 100.0;

  switch (profile.shape)
  {
  case ArchShape::Horseshoe:
    return {pointedHalf(
      1.0,
      std::min(radians(std::clamp(profile.closing, 0.0, 60.0)), maxClosingAngle(1.0)),
      perTurn)};
  case ArchShape::PointedHorseshoe:
    return {pointedHalf(
      pointedRadius,
      std::min(
        radians(std::clamp(profile.closing, 0.0, 60.0)), maxClosingAngle(pointedRadius)),
      perTurn)};
  case ArchShape::Multifoil:
    return {
      pointedHalf(1.0, 0.0, perTurn),
      std::clamp(profile.lobes, size_t{3}, size_t{15}),
      0.7};
  case ArchShape::Pointed:
    return {pointedHalf(pointedRadius, 0.0, perTurn)};
  case ArchShape::Ogee:
    return {ogeeHalf(
      0.0, radians(std::clamp(profile.ogeeBulge, 20.0, 90.0)), tipShare, perTurn)};
  case ArchShape::Tudor:
    return {tudorHalf(std::clamp(profile.tudorFlatness, 0.0, 100.0) / 100.0, perTurn)};
  case ArchShape::Trefoil:
    return {
      pointedHalf(2.0, 0.0, perTurn),
      3,
      std::clamp(profile.lobeSize, 10.0, 100.0) / 100.0};
  case ArchShape::Onion: {
    const auto shoulder = radians(60.0);
    auto swell = radians(std::clamp(profile.onionBulge, 0.0, 60.0));
    while (swell > 0.0 && onionFootX(swell, shoulder, tipShare) > -0.25)
    {
      swell = std::max(0.0, swell - radians(1.0));
    }
    return {ogeeHalf(swell, shoulder, tipShare, perTurn)};
  }
  case ArchShape::Cusped:
    return {
      pointedHalf(2.0, 0.0, perTurn),
      std::clamp(profile.cusps, size_t{2}, size_t{24}) + 1,
      std::clamp(profile.cuspDepth, 10.0, 100.0) / 100.0};
  case ArchShape::Round:
  case ArchShape::MoonGate:
  case ArchShape::FlaredLintel:
    break;
  }
  return {};
}

ArchShapePieces bandPieces(
  const vm::bbox2d& box,
  const double thickness,
  const size_t perTurn,
  const bool spandrel,
  const ArchProfile& profile)
{
  const auto band = bandProfile(profile, perTurn);
  if (band.half.size() < 2)
  {
    return {};
  }

  const auto halfWidth = box.size().x() / 2.0;
  const auto height = box.size().y();
  const auto cx = box.min.x() + halfWidth;
  const auto vMin = box.min.y();
  const auto center = vm::vec2d{cx, vMin};

  const auto apexIndex = band.half.size() - 1;
  const auto outerChain =
    snapToBox(fitProfile(band.half, cx, vMin, halfWidth, height), box);
  const auto outer =
    cleanChain(angledArchChain(outerChain, center), outerChain[apexIndex]);

  const auto t = std::max(0.0, thickness);
  const auto innerHalfWidth = halfWidth - t;
  const auto innerHeight = height - t;

  auto inner = pointChain(center);
  if (innerHalfWidth >= 1.0 && innerHeight >= 1.0)
  {
    if (band.lobes > 0)
    {
      // Scallop a finely sampled base so that the lobes follow the curve closely.
      const auto dense = bandProfile(profile, 720).half;
      const auto base = fitProfile(dense, cx, vMin, innerHalfWidth, innerHeight);
      auto lobed = scallop(base, center, band.lobes, band.lobeDepthShare, perTurn);
      inner = cleanChain(angledArchChain(
        lobed.empty() ? fitProfile(band.half, cx, vMin, innerHalfWidth, innerHeight)
                      : std::move(lobed),
        center));
    }
    else
    {
      const auto innerChain =
        fitProfile(band.half, cx, vMin, innerHalfWidth, innerHeight);
      inner = cleanChain(angledArchChain(innerChain, center), innerChain[apexIndex]);
    }
  }

  auto result = ArchShapePieces{};
  result.arch = radialPieces(inner, outer, center, result.dropped);
  if (spandrel)
  {
    result.spandrel = radialPieces(
      outer, angledArchChain(boxChain(box), center), center, result.dropped, true);
  }
  return result;
}

// Splits a closed counter-clockwise chain that is star-shaped about center into its upper
// half (angles pi down to 0) and its lower half (0 down to -pi).
std::pair<AngledChain, AngledChain> splitClosedChain(
  const Chain& closed, const vm::vec2d& center)
{
  struct Vertex
  {
    vm::vec2d point;
    double angle;
  };

  auto vertices = std::vector<Vertex>{};
  for (const auto& p : closed)
  {
    auto angle = std::atan2(p.y() - center.y(), p.x() - center.x());
    if (angle <= -Pi + 1e-12)
    {
      angle = Pi;
    }
    vertices.push_back({p, angle});
  }
  std::ranges::sort(
    vertices, [](const auto& a, const auto& b) { return a.angle > b.angle; });

  auto unique = std::vector<Vertex>{};
  for (const auto& v : vertices)
  {
    if (unique.empty() || unique.back().angle - v.angle > 1e-12)
    {
      unique.push_back(v);
    }
  }

  const auto n = unique.size();
  const auto at = [&](const double angle) {
    for (size_t k = 0; k < n; ++k)
    {
      if (std::abs(unique[k].angle - angle) <= 1e-12)
      {
        return unique[k].point;
      }
    }
    if (angle >= Pi - 1e-12)
    {
      return rayHit(center, Pi, unique.front().point, unique.back().point);
    }
    for (size_t k = 0; k + 1 < n; ++k)
    {
      if (unique[k].angle > angle && angle > unique[k + 1].angle)
      {
        return rayHit(center, angle, unique[k].point, unique[k + 1].point);
      }
    }
    return rayHit(center, angle, unique.back().point, unique.front().point);
  };

  auto upper = AngledChain{{at(Pi)}, {Pi}};
  auto lower = AngledChain{{at(0.0)}, {0.0}};
  for (const auto& v : unique)
  {
    if (v.angle > 1e-12 && v.angle < Pi - 1e-12)
    {
      upper.points.push_back(v.point);
      upper.angles.push_back(v.angle);
    }
    else if (v.angle < -1e-12)
    {
      lower.points.push_back(v.point);
      lower.angles.push_back(v.angle);
    }
  }
  upper.points.push_back(at(0.0));
  upper.angles.push_back(0.0);
  lower.points.push_back(at(Pi));
  lower.angles.push_back(-Pi);

  return {cleanChain(upper), cleanChain(lower)};
}

Chain ellipse(const vm::vec2d& center, const double a, const double b, const size_t n)
{
  auto chain = Chain{};
  for (size_t k = 0; k < n; ++k)
  {
    const auto phi = vm::Cd::two_pi() * double(k) / double(n);
    chain.emplace_back(center.x() + a * std::cos(phi), center.y() + b * std::sin(phi));
  }
  return chain;
}

ArchShapePieces moonGatePieces(
  const vm::bbox2d& box,
  const double thickness,
  const size_t perTurn,
  const bool spandrel,
  const ArchProfile& profile)
{
  const auto center = box.center();
  const auto a = box.size().x() / 2.0;
  const auto b = box.size().y() / 2.0;
  const auto n = std::max(size_t{4}, perTurn);

  const auto outer =
    splitClosedChain(snapClosedToBox(ellipse(center, a, b, n), box), center);

  const auto t = std::max(0.0, thickness);
  const auto ai = a - t;
  const auto bi = b - t;

  auto innerUpper = pointChain(center);
  auto innerLower = pointChain(center);
  if (ai >= 1.0 && bi >= 1.0)
  {
    // The opening is the inner circle with its bottom cut off flat by the sill.
    const auto sill = std::clamp(profile.sillHeight, 0.0, 0.8 * bi);
    const auto q = (bi - sill) / bi;
    const auto alpha = std::asin(std::clamp(q, 0.0, 1.0));
    const auto sillY = center.y() - bi * q;

    auto opening = Chain{vm::vec2d{center.x() + ai * std::cos(alpha), sillY}};
    for (size_t k = 0; k < n; ++k)
    {
      const auto phi = -Pi / 2.0 + vm::Cd::two_pi() * double(k) / double(n);
      if (phi > -alpha + 1e-9 && phi < Pi + alpha - 1e-9)
      {
        opening.emplace_back(
          center.x() + ai * std::cos(phi), center.y() + bi * std::sin(phi));
      }
    }
    opening.emplace_back(center.x() - ai * std::cos(alpha), sillY);

    std::tie(innerUpper, innerLower) = splitClosedChain(opening, center);
  }

  auto result = ArchShapePieces{};
  for (auto& piece : radialPieces(innerUpper, outer.first, center, result.dropped))
  {
    result.arch.push_back(std::move(piece));
  }
  for (auto& piece : radialPieces(innerLower, outer.second, center, result.dropped))
  {
    result.arch.push_back(std::move(piece));
  }

  if (spandrel)
  {
    const auto bounds = splitClosedChain(
      {box.min,
       vm::vec2d{box.max.x(), box.min.y()},
       box.max,
       vm::vec2d{box.min.x(), box.max.y()}},
      center);
    for (auto& piece :
         radialPieces(outer.first, bounds.first, center, result.dropped, true))
    {
      result.spandrel.push_back(std::move(piece));
    }
    for (auto& piece :
         radialPieces(outer.second, bounds.second, center, result.dropped, true))
    {
      result.spandrel.push_back(std::move(piece));
    }
  }
  return result;
}

/*
 * A flat beam across the top of the box whose ends sweep up to the top corners. The top
 * of the beam is flat in the middle and rises along a parabola over the flare length at
 * each end; the beam keeps its depth measured vertically.
 */
ArchShapePieces lintelPieces(
  const vm::bbox2d& box, const size_t perTurn, const ArchProfile& profile)
{
  const auto halfWidth = box.size().x() / 2.0;
  const auto height = box.size().y();
  const auto depth = std::clamp(profile.beamDepth, MinEdge, height);
  auto flareLength = std::clamp(profile.flareLength, 0.0, halfWidth);
  if (flareLength < 1.0)
  {
    flareLength = 0.0;
  }
  else if (halfWidth - flareLength < MinEdge / 2.0)
  {
    flareLength = halfWidth;
  }
  // The flare rises at most twice its length, and not so steeply that the slanted beam
  // becomes thinner than MinEdge across its perpendicular width.
  const auto maxSlope =
    std::sqrt(std::max(0.0, (depth / MinEdge) * (depth / MinEdge) - 1.0));
  const auto flareHeight =
    flareLength > 0.0
      ? std::clamp(
          profile.flareHeight,
          0.0,
          std::min(std::min(height - depth, 2.0 * flareLength), 0.5 * flareLength * maxSlope))
      : 0.0;

  const auto topMid = box.max.y() - flareHeight;
  const auto segments =
    flareHeight > 0.0
      ? std::max(
          size_t{1},
          std::min(
            std::clamp((perTurn + 3) / 4, size_t{2}, size_t{32}), size_t(flareLength)))
      : size_t{1};

  const auto top = [&](const double u) { return topMid + flareHeight * u * u; };
  const auto quad =
    [&](const double x0, const double t0, const double x1, const double t1) {
      return Polygon{
        vm::vec2d{x0, t0 - depth},
        vm::vec2d{x1, t1 - depth},
        vm::vec2d{x1, t1},
        vm::vec2d{x0, t0},
      };
    };

  auto pieces = std::vector<Polygon>{};
  if (flareLength > 0.0)
  {
    for (size_t j = segments; j > 0; --j)
    {
      const auto u0 = double(j) / double(segments);
      const auto u1 = double(j - 1) / double(segments);
      pieces.push_back(quad(
        box.min.x() + flareLength * (1.0 - u0),
        top(u0),
        box.min.x() + flareLength * (1.0 - u1),
        top(u1)));
    }
  }

  const auto midMin = box.min.x() + flareLength;
  const auto midMax = box.max.x() - flareLength;
  if (midMax - midMin > 1e-9)
  {
    pieces.push_back(quad(midMin, topMid, midMax, topMid));
  }

  if (flareLength > 0.0)
  {
    for (size_t j = 0; j < segments; ++j)
    {
      const auto u0 = double(j) / double(segments);
      const auto u1 = double(j + 1) / double(segments);
      pieces.push_back(quad(
        box.max.x() - flareLength * (1.0 - u0),
        top(u0),
        box.max.x() - flareLength * (1.0 - u1),
        top(u1)));
    }
  }

  auto result = ArchShapePieces{};
  result.arch = finishPieces(std::move(pieces), result.dropped);
  return result;
}

struct ArchAxes
{
  size_t tunnel;
  size_t span;
  size_t vertical;
};

// The same layout as BrushBuilder::createArch: arches rise along world Z where possible.
ArchAxes archAxes(const vm::axis::type axis)
{
  switch (axis)
  {
  case vm::axis::x:
    return {vm::axis::x, vm::axis::y, vm::axis::z};
  case vm::axis::y:
    return {vm::axis::y, vm::axis::x, vm::axis::z};
  default: // vm::axis::z
    return {vm::axis::z, vm::axis::x, vm::axis::y};
  }
}

vm::vec3d archPoint(const ArchAxes& axes, const vm::vec2d& p, const double w)
{
  auto result = vm::vec3d{};
  result[axes.span] = p.x();
  result[axes.vertical] = p.y();
  result[axes.tunnel] = w;
  return result;
}

} // namespace

ArchStyle archStyle(const ArchShape shape)
{
  switch (shape)
  {
  case ArchShape::Round:
    return ArchStyle::Round;
  case ArchShape::Horseshoe:
  case ArchShape::PointedHorseshoe:
  case ArchShape::Multifoil:
    return ArchStyle::Arabic;
  case ArchShape::Pointed:
  case ArchShape::Ogee:
  case ArchShape::Tudor:
  case ArchShape::Trefoil:
    return ArchStyle::Gothic;
  case ArchShape::Onion:
  case ArchShape::Cusped:
  case ArchShape::MoonGate:
  case ArchShape::FlaredLintel:
    return ArchStyle::Oriental;
  }
  return ArchStyle::Round;
}

const std::vector<ArchShape>& archShapes(const ArchStyle style)
{
  static const auto round = std::vector<ArchShape>{ArchShape::Round};
  static const auto arabic = std::vector<ArchShape>{
    ArchShape::Horseshoe, ArchShape::PointedHorseshoe, ArchShape::Multifoil};
  static const auto gothic = std::vector<ArchShape>{
    ArchShape::Pointed, ArchShape::Ogee, ArchShape::Tudor, ArchShape::Trefoil};
  static const auto oriental = std::vector<ArchShape>{
    ArchShape::Onion, ArchShape::Cusped, ArchShape::MoonGate, ArchShape::FlaredLintel};

  switch (style)
  {
  case ArchStyle::Round:
    return round;
  case ArchStyle::Arabic:
    return arabic;
  case ArchStyle::Gothic:
    return gothic;
  case ArchStyle::Oriental:
    return oriental;
  }
  return round;
}

bool archShapeUsesThickness(const ArchShape shape)
{
  return shape != ArchShape::FlaredLintel;
}

bool archShapeUsesSpandrel(const ArchShape shape)
{
  return shape != ArchShape::FlaredLintel;
}

size_t archSegmentsPerTurn(const CircleShape& circleShape)
{
  return std::visit(
    kdl::overload(
      [](const EdgeAlignedCircle& c) { return std::max(size_t{3}, c.numSides); },
      [](const VertexAlignedCircle& c) { return std::max(size_t{3}, c.numSides); },
      [](const ScalableCircle& c) {
        return size_t{12} << std::min(c.precision, size_t{3});
      }),
    circleShape);
}

ArchShapePieces makeArchShapePieces(
  const vm::bbox2d& box,
  const double thickness,
  const size_t segmentsPerTurn,
  const bool spandrel,
  const ArchProfile& profile)
{
  // The bounds are often degenerate mid-drag; emit nothing rather than erroring.
  if (box.size().x() < 1.0 || box.size().y() < 1.0)
  {
    return {};
  }

  const auto perTurn = std::clamp(segmentsPerTurn, size_t{3}, size_t{256});
  switch (profile.shape)
  {
  case ArchShape::Round:
    return {};
  case ArchShape::MoonGate:
    return moonGatePieces(box, thickness, perTurn, spandrel, profile);
  case ArchShape::FlaredLintel:
    return lintelPieces(box, perTurn, profile);
  case ArchShape::Horseshoe:
  case ArchShape::PointedHorseshoe:
  case ArchShape::Multifoil:
  case ArchShape::Pointed:
  case ArchShape::Ogee:
  case ArchShape::Tudor:
  case ArchShape::Trefoil:
  case ArchShape::Onion:
  case ArchShape::Cusped:
    break;
  }
  return bandPieces(box, thickness, perTurn, spandrel, profile);
}

std::vector<std::vector<vm::vec3d>> makeArchShapeBrushPoints(
  const vm::bbox3d& bounds,
  const double thickness,
  const CircleShape& circleShape,
  const vm::axis::type axis,
  const bool spandrel,
  const ArchProfile& profile,
  size_t* dropped)
{
  const auto axes = archAxes(axis);
  const auto wMin = bounds.min[axes.tunnel];
  const auto wMax = bounds.max[axes.tunnel];
  const auto depth = wMax - wMin;
  if (depth < MinEdge)
  {
    if (dropped)
    {
      *dropped = 0u;
    }
    return {};
  }

  const auto box = vm::bbox2d{
    {bounds.min[axes.span], bounds.min[axes.vertical]},
    {bounds.max[axes.span], bounds.max[axes.vertical]}};
  const auto pieces = makeArchShapePieces(
    box, thickness, archSegmentsPerTurn(circleShape), spandrel, profile);

  auto result = std::vector<std::vector<vm::vec3d>>{};
  auto droppedCount = pieces.dropped;
  const auto extrude = [&](const auto& polygons) {
    for (const auto& rawPolygon : polygons)
    {
      const auto polygon = simplifyForBrush(rawPolygon, depth);
      if (polygon.empty())
      {
        ++droppedCount;
        continue;
      }
      auto points = std::vector<vm::vec3d>{};
      points.reserve(polygon.size() * 2);
      for (const auto& p : polygon)
      {
        points.push_back(archPoint(axes, p, wMin));
        points.push_back(archPoint(axes, p, wMax));
      }
      result.push_back(std::move(points));
    }
  };
  extrude(pieces.arch);
  extrude(pieces.spandrel);
  if (dropped)
  {
    *dropped = droppedCount;
  }
  return result;
}

Result<std::vector<Brush>> createArchShapeBrushes(
  const BrushBuilder& builder,
  const vm::bbox3d& bounds,
  const double thickness,
  const CircleShape& circleShape,
  const vm::axis::type axis,
  const bool spandrel,
  const ArchProfile& profile,
  const std::string& materialName,
  size_t* dropped)
{
  auto brushes = std::vector<Brush>{};
  for (const auto& points : makeArchShapeBrushPoints(
         bounds, thickness, circleShape, axis, spandrel, profile, dropped))
  {
    if (auto brush = builder.createBrush(points, materialName); brush.is_success())
    {
      brushes.push_back(std::move(brush.value()));
    }
    else if (dropped)
    {
      ++(*dropped);
    }
  }
  return Result<std::vector<Brush>>{std::move(brushes)};
}

} // namespace tb::mdl

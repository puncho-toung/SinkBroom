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

#include "mdl/StairShapes.h"

#include "vm/constants.h"
#include "vm/scalar.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>

namespace tb::mdl
{
namespace
{

using Polygon = std::vector<vm::vec2d>;

constexpr double TwoPi = 2.0 * vm::Cd::pi();

double sanitizeStepHeight(const double stepHeight)
{
  return std::max(1.0, std::abs(stepHeight));
}

double cross2(const vm::vec2d& a, const vm::vec2d& b)
{
  return a.x() * b.y() - a.y() * b.x();
}

double signedArea(const Polygon& poly)
{
  auto area = 0.0;
  for (size_t i = 0; i < poly.size(); ++i)
  {
    area += cross2(poly[i], poly[(i + 1) % poly.size()]);
  }
  return area / 2.0;
}

/** Keeps the part of a convex polygon where dot(normal, p) >= offset. */
Polygon clipHalfPlane(const Polygon& poly, const vm::vec2d& normal, const double offset)
{
  auto result = Polygon{};
  for (size_t i = 0; i < poly.size(); ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1) % poly.size()];
    const auto da = vm::dot(normal, a) - offset;
    const auto db = vm::dot(normal, b) - offset;
    if (da >= 0.0)
    {
      result.push_back(a);
    }
    if ((da >= 0.0) != (db >= 0.0))
    {
      result.push_back(a + (b - a) * (da / (da - db)));
    }
  }
  return result;
}

Polygon clipToRect(Polygon poly, const vm::vec2d& min, const vm::vec2d& max)
{
  poly = clipHalfPlane(poly, vm::vec2d{1, 0}, min.x());
  poly = clipHalfPlane(poly, vm::vec2d{-1, 0}, -max.x());
  poly = clipHalfPlane(poly, vm::vec2d{0, 1}, min.y());
  poly = clipHalfPlane(poly, vm::vec2d{0, -1}, -max.y());
  return poly;
}

double triangleArea(const vm::vec2d& a, const vm::vec2d& b, const vm::vec2d& c)
{
  return std::abs(cross2(b - a, c - a)) / 2.0;
}

double minWidth(const Polygon& poly)
{
  auto result = std::numeric_limits<double>::max();
  for (size_t i = 0; i < poly.size(); ++i)
  {
    const auto& a = poly[i];
    const auto dir = vm::normalize(poly[(i + 1) % poly.size()] - a);
    auto farthest = 0.0;
    for (const auto& p : poly)
    {
      farthest = std::max(farthest, cross2(dir, p - a));
    }
    result = std::min(result, farthest);
  }
  return result;
}

/**
 * Turns a convex polygon into one that makes a clean brush: counter-clockwise, no
 * shallow nearly-collinear corners (within chordTol of their neighbours' chord), no edge
 * shorter than StairMinFeature and nowhere thinner than thinTol. Corners are only ever
 * removed, never moved, so the result lies inside the input. Returns an empty polygon
 * if nothing clean is left.
 */
Polygon cleanPolygon(
  Polygon poly, const double hullTol, const double chordTol, const double thinTol)
{
  if (poly.size() < 3)
  {
    return {};
  }
  if (signedArea(poly) < 0.0)
  {
    std::reverse(poly.begin(), poly.end());
  }

  const auto removeAt = [&](const size_t i) {
    poly.erase(poly.begin() + std::ptrdiff_t(i));
  };

  // Cosine of 45 degrees: obtuse corners turning less than 45 degrees (interior angle
  // above 135 degrees) count as shallow curve corners for the 4x chord tolerance.
  constexpr double ShallowTurnCos = 0.7071067811865475;

  for (auto changed = true; changed && poly.size() >= 3;)
  {
    changed = false;

    // remove nearly coincident, collinear, and shallow nearly-collinear corners
    while (poly.size() >= 3)
    {
      const auto n = poly.size();
      auto minDist = std::numeric_limits<double>::max();
      auto minIndex = size_t{0};
      auto found = false;
      for (size_t i = 0; i < n; ++i)
      {
        const auto& prev = poly[(i + n - 1) % n];
        const auto& cur = poly[i];
        const auto& next = poly[(i + 1) % n];
        const auto e1 = cur - prev;
        const auto e2 = next - cur;
        const auto l1 = vm::length(e1);
        const auto l2 = vm::length(e2);
        const auto chord = next - prev;
        const auto base = vm::length(chord);
        const auto dist =
          base > 1e-9 ? std::abs(cross2(chord, cur - prev)) / base : 0.0;

        if (l1 < 1e-6 || l2 < 1e-6 || base < 1e-9 || dist < 1e-3)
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
            otherSide = std::max(otherSide, cross2(chord, poly[k] - prev) / base);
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
      removeAt(minIndex);
      changed = true;
    }

    // remove short edges, dropping the corner whose removal loses less area
    if (poly.size() >= 3)
    {
      auto shortest = std::numeric_limits<double>::max();
      auto shortestIndex = size_t{0};
      for (size_t i = 0; i < poly.size(); ++i)
      {
        const auto length = vm::length(poly[(i + 1) % poly.size()] - poly[i]);
        if (length < shortest)
        {
          shortest = length;
          shortestIndex = i;
        }
      }
      if (shortest < StairMinFeature - 1e-9)
      {
        const auto n = poly.size();
        const auto i = shortestIndex;
        const auto j = (i + 1) % n;
        const auto lossI = triangleArea(poly[(i + n - 1) % n], poly[i], poly[j]);
        const auto lossJ = triangleArea(poly[i], poly[j], poly[(j + 1) % n]);
        removeAt(lossI <= lossJ ? i : j);
        changed = true;
      }
    }
  }

  if (poly.size() < 3 || signedArea(poly) <= 0.0 || minWidth(poly) < thinTol - 1e-9)
  {
    return {};
  }
  return poly;
}

class Builder
{
private:
  StairShapeResult& m_result;

public:
  explicit Builder(StairShapeResult& result)
    : m_result{result}
  {
  }

  /** Adds the prism of the given polygon between bottom and top, if it is clean. */
  void add(
    const Polygon& poly,
    const double bottom,
    const double top,
    const size_t step,
    const bool countDropped = true)
  {
    const auto height = top - bottom;
    if (poly.size() < 3 || height < StairMinFeature - 1e-9)
    {
      if (countDropped)
      {
        ++m_result.dropped;
      }
      return;
    }

    auto polyBounds = vm::bbox2d{poly.front(), poly.front()};
    for (const auto& p : poly)
    {
      polyBounds = vm::merge(polyBounds, p);
    }
    const auto maxExtent =
      std::max({polyBounds.size().x(), polyBounds.size().y(), height});
    const auto hullTol =
      std::max(vm::constants<double>::point_status_epsilon(), maxExtent / 100000.0);
    const auto chordTol = std::max(1e-3, 4.0 * hullTol);
    const auto thinTol = std::max(StairMinFeature, 1.5 * hullTol);

    if (height < thinTol - 1e-9)
    {
      if (countDropped)
      {
        ++m_result.dropped;
      }
      return;
    }

    const auto clean = cleanPolygon(poly, hullTol, chordTol, thinTol);
    if (clean.empty())
    {
      if (countDropped)
      {
        ++m_result.dropped;
      }
      return;
    }

    auto points = std::vector<vm::vec3d>{};
    points.reserve(clean.size() * 2);
    for (const auto& p : clean)
    {
      points.emplace_back(p.x(), p.y(), bottom);
    }
    for (const auto& p : clean)
    {
      points.emplace_back(p.x(), p.y(), top);
    }
    m_result.brushes.push_back(std::move(points));
    m_result.stepOfBrush.push_back(step);
  }

  void addWall(
    const Polygon& poly, const double bottom, const double top, const size_t wallStepIndex)
  {
    add(poly, bottom, top, wallStepIndex, false);
  }
};

double enclosureWallThickness(const double span)
{
  if (span >= 128.0)
  {
    return 16.0;
  }
  if (span >= 32.0)
  {
    return 8.0;
  }
  if (span >= 16.0)
  {
    return 4.0;
  }
  if (span >= 4.0 * StairMinFeature)
  {
    return span * 0.25;
  }
  return 0.0;
}

Polygon rectPolygon(const vm::vec2d& min, const vm::vec2d& max)
{
  return Polygon{
    min,
    vm::vec2d{max.x(), min.y()},
    max,
    vm::vec2d{min.x(), max.y()},
  };
}

void emitLinearEnclosureWalls(
  Builder& builder,
  const vm::bbox3d& bounds,
  const size_t axis,
  const size_t lateral,
  const double wallT,
  const size_t wallStepIndex)
{
  auto w1Min = vm::vec2d{};
  auto w1Max = vm::vec2d{};
  w1Min[axis] = bounds.min[axis];
  w1Max[axis] = bounds.max[axis];
  w1Min[lateral] = bounds.min[lateral];
  w1Max[lateral] = bounds.min[lateral] + wallT;
  builder.addWall(rectPolygon(w1Min, w1Max), bounds.min.z(), bounds.max.z(), wallStepIndex);

  auto w2Min = vm::vec2d{};
  auto w2Max = vm::vec2d{};
  w2Min[axis] = bounds.min[axis];
  w2Max[axis] = bounds.max[axis];
  w2Min[lateral] = bounds.max[lateral] - wallT;
  w2Max[lateral] = bounds.max[lateral];
  builder.addWall(rectPolygon(w2Min, w2Max), bounds.min.z(), bounds.max.z(), wallStepIndex);
}

double rayEllipseExit(
  const vm::vec2d& p,
  const vm::vec2d& d,
  const vm::vec2d& center,
  const double halfX,
  const double halfY)
{
  if (halfX <= 1e-9 || halfY <= 1e-9)
  {
    return 0.0;
  }
  const auto q = p - center;
  const double invA2 = 1.0 / (halfX * halfX);
  const double invB2 = 1.0 / (halfY * halfY);
  const double a = d.x() * d.x() * invA2 + d.y() * d.y() * invB2;
  const double b = 2.0 * (q.x() * d.x() * invA2 + q.y() * d.y() * invB2);
  const double c = q.x() * q.x() * invA2 + q.y() * q.y() * invB2 - 1.0;
  const double disc = b * b - 4.0 * a * c;
  if (a <= 1e-12 || disc < 0.0)
  {
    return 0.0;
  }
  return std::max(0.0, (-b + std::sqrt(disc)) / (2.0 * a));
}

size_t stairAxis(const StairPlanDirection direction)
{
  return direction == StairPlanDirection::PosY || direction == StairPlanDirection::NegY
           ? 1u
           : 0u;
}

bool isPositive(const StairPlanDirection direction)
{
  return direction == StairPlanDirection::PosX || direction == StairPlanDirection::PosY;
}

double directionAngle(const StairPlanDirection direction)
{
  switch (direction)
  {
  case StairPlanDirection::PosX:
    return 0.0;
  case StairPlanDirection::PosY:
    return vm::Cd::half_pi();
  case StairPlanDirection::NegX:
    return vm::Cd::pi();
  case StairPlanDirection::NegY:
    return 3.0 * vm::Cd::half_pi();
  }
  return 0.0;
}

vm::vec2d unit(const double angle)
{
  return vm::vec2d{std::cos(angle), std::sin(angle)};
}

/** Distance from p (inside the rectangle) along the unit vector d to its border. */
double rayExit(
  const vm::vec2d& p, const vm::vec2d& d, const vm::vec2d& min, const vm::vec2d& max)
{
  auto result = std::numeric_limits<double>::max();
  for (size_t i = 0; i < 2; ++i)
  {
    if (d[i] > 1e-12)
    {
      result = std::min(result, (max[i] - p[i]) / d[i]);
    }
    else if (d[i] < -1e-12)
    {
      result = std::min(result, (min[i] - p[i]) / d[i]);
    }
  }
  return std::max(0.0, result);
}

/** Whether the angular ranges of two spiral steps cover a common angle, one or more
 * turns apart. */
bool sectorsOverlap(const size_t upper, const size_t lower, const double delta)
{
  const auto diff = delta * double(upper - lower);
  const auto m = std::round(diff / TwoPi);
  for (const auto turns : {m - 1.0, m, m + 1.0})
  {
    if (turns >= 1.0 && std::abs(diff - TwoPi * turns) < delta - 1e-9)
    {
      return true;
    }
  }
  return false;
}

bool hasUsableBounds(const vm::bbox3d& bounds)
{
  const auto size = bounds.size();
  return size.x() >= StairMinFeature - 1e-9 && size.y() >= StairMinFeature - 1e-9
         && size.z() >= StairMinFeature - 1e-9;
}

} // namespace

size_t stairStepCount(const vm::bbox3d& bounds, const double stepHeight)
{
  const auto height = bounds.size().z();
  if (!std::isfinite(height) || height <= 0.0)
  {
    return size_t{1};
  }
  return std::max(size_t{1}, size_t(std::ceil(height / sanitizeStepHeight(stepHeight))));
}

double stairStepTop(const vm::bbox3d& bounds, const double stepHeight, const size_t i)
{
  return std::min(
    bounds.min.z() + sanitizeStepHeight(stepHeight) * double(i + 1), bounds.max.z());
}

StairShapeResult makeSquareStairs(
  const vm::bbox3d& bounds, const SquareStairParams& params)
{
  auto result = StairShapeResult{};
  auto builder = Builder{result};

  const auto numSteps = stairStepCount(bounds, params.stepHeight);
  result.stepCount = numSteps;
  if (!hasUsableBounds(bounds))
  {
    result.dropped = result.stepCount;
    return result;
  }

  const auto axis = stairAxis(params.direction);
  const auto lateral = 1u - axis;
  const auto positive = isPositive(params.direction);
  const auto treadDepth = bounds.size()[axis] / double(numSteps);
  const auto thickness = std::max(StairMinFeature, params.thickness);

  const auto wallT =
    params.enclosed ? enclosureWallThickness(bounds.size()[lateral]) : 0.0;
  const auto buildEnclosure =
    params.enclosed && wallT >= StairMinFeature
    && (bounds.size()[lateral] - 2.0 * wallT) >= StairMinFeature;
  const auto stepLatMin =
    buildEnclosure ? (bounds.min[lateral] + wallT) : bounds.min[lateral];
  const auto stepLatMax =
    buildEnclosure ? (bounds.max[lateral] - wallT) : bounds.max[lateral];

  for (size_t i = 0; i < numSteps; ++i)
  {
    auto min = vm::vec2d{bounds.min.x(), bounds.min.y()};
    auto max = vm::vec2d{bounds.max.x(), bounds.max.y()};
    min[lateral] = stepLatMin;
    max[lateral] = stepLatMax;
    const auto top = stairStepTop(bounds, params.stepHeight, i);
    auto bottom = bounds.min.z();

    if (params.buildMode == StairBuildMode::HorizontalLayers)
    {
      bottom = i == 0 ? bounds.min.z() : stairStepTop(bounds, params.stepHeight, i - 1);
      if (positive)
      {
        min[axis] = bounds.min[axis] + treadDepth * double(i);
        max[axis] = bounds.max[axis];
      }
      else
      {
        min[axis] = bounds.min[axis];
        max[axis] = bounds.max[axis] - treadDepth * double(i);
      }
    }
    else
    {
      if (positive)
      {
        min[axis] = bounds.min[axis] + treadDepth * double(i);
        max[axis] = i + 1 == numSteps ? bounds.max[axis]
                                      : bounds.min[axis] + treadDepth * double(i + 1);
      }
      else
      {
        max[axis] = bounds.max[axis] - treadDepth * double(i);
        min[axis] = i + 1 == numSteps ? bounds.min[axis]
                                      : bounds.max[axis] - treadDepth * double(i + 1);
      }

      if (params.buildMode == StairBuildMode::Floating)
      {
        bottom = std::max(bounds.min.z(), top - thickness);
      }
    }

    builder.add(rectPolygon(min, max), bottom, top, i);
  }

  if (buildEnclosure)
  {
    emitLinearEnclosureWalls(builder, bounds, axis, lateral, wallT, numSteps);
  }

  return result;
}

StairShapeResult makeFloatingStairs(
  const vm::bbox3d& bounds, const FloatingStairParams& params)
{
  return makeSquareStairs(
    bounds,
    SquareStairParams{
      params.stepHeight,
      params.direction,
      StairBuildMode::Floating,
      params.thickness});
}

StairShapeResult makeSpiralStairs(
  const vm::bbox3d& bounds, const SpiralStairParams& params)
{
  auto result = StairShapeResult{};
  auto builder = Builder{result};

  const auto numSteps = stairStepCount(bounds, params.stepHeight);
  result.stepCount = numSteps;
  if (!hasUsableBounds(bounds))
  {
    result.dropped = result.stepCount;
    return result;
  }

  const auto rectMin = vm::vec2d{bounds.min.x(), bounds.min.y()};
  const auto rectMax = vm::vec2d{bounds.max.x(), bounds.max.y()};
  const auto center = (rectMin + rectMax) / 2.0;
  const auto halfX = (rectMax.x() - rectMin.x()) / 2.0;
  const auto halfY = (rectMax.y() - rectMin.y()) / 2.0;
  const auto radius = std::min(halfX, halfY);

  auto wallT = params.enclosed ? enclosureWallThickness(2.0 * radius) : 0.0;
  bool buildEnclosure = false;
  if (params.enclosed && wallT >= StairMinFeature)
  {
    const auto maxWallT = radius - std::max(0.0, params.innerRadius) - StairMinFeature;
    if (maxWallT >= StairMinFeature)
    {
      wallT = std::min(wallT, maxWallT);
      buildEnclosure = true;
    }
    else
    {
      wallT = 0.0;
    }
  }

  const auto stepRectMin = buildEnclosure ? (rectMin + vm::vec2d{wallT, wallT}) : rectMin;
  const auto stepRectMax = buildEnclosure ? (rectMax - vm::vec2d{wallT, wallT}) : rectMax;
  const auto stepRect = rectPolygon(stepRectMin, stepRectMax);
  const auto stepHalfX = buildEnclosure ? (halfX - wallT) : halfX;
  const auto stepHalfY = buildEnclosure ? (halfY - wallT) : halfY;
  const auto stepRadius = std::min(stepHalfX, stepHalfY);

  // one step covers at most a full turn
  const auto turn = std::clamp(
    vm::to_radians(std::abs(params.turnDegrees)), 1e-3, TwoPi * double(numSteps));
  const auto delta = turn / double(numSteps);
  const auto sign = params.clockwise ? -1.0 : 1.0;
  const auto startAngle = directionAngle(params.direction);
  const auto innerRadius =
    std::clamp(params.innerRadius, 0.0, std::max(0.0, stepRadius - StairMinFeature));
  const auto thickness = std::max(StairMinFeature, params.thickness);

  const auto ellipsePointWithRadii = [&](const double angle, const double rx, const double ry) {
    const auto d = unit(angle);
    const auto r =
      1.0 / std::sqrt((d.x() * d.x()) / (rx * rx) + (d.y() * d.y()) / (ry * ry));
    return center + d * r;
  };
  const auto stepEllipsePoint = [&](const double angle) {
    return ellipsePointWithRadii(angle, stepHalfX, stepHalfY);
  };
  const auto outerEllipsePoint = [&](const double angle) {
    return ellipsePointWithRadii(angle, halfX, halfY);
  };

  const auto emitWedges = [&](
                            const double lo,
                            const double hi,
                            const double maxChunk,
                            const double bottom,
                            const double top,
                            const size_t step) {
    const auto numPieces =
      std::max(size_t{1}, size_t(std::ceil((hi - lo) / maxChunk - 1e-9)));
    for (size_t k = 0; k < numPieces; ++k)
    {
      const auto b0 = lo + (hi - lo) * double(k) / double(numPieces);
      const auto b1 = lo + (hi - lo) * double(k + 1) / double(numPieces);
      const auto d0 = unit(b0);
      const auto d1 = unit(b1);

      auto poly = Polygon{};
      if (params.shape == SpiralStepShape::BoxWedges)
      {
        poly = clipHalfPlane(stepRect, vm::vec2d{-d0.y(), d0.x()}, cross2(d0, center));
        poly = clipHalfPlane(poly, vm::vec2d{d1.y(), -d1.x()}, -cross2(d1, center));
        if (innerRadius > 0.0)
        {
          const auto dm = unit((b0 + b1) / 2.0);
          poly = clipHalfPlane(
            poly, dm, vm::dot(dm, center) + innerRadius * std::cos((b1 - b0) / 2.0));
        }
      }
      else
      {
        const auto numSegments =
          std::max(size_t{1}, size_t(std::ceil((b1 - b0) / (vm::Cd::pi() / 12.0))));
        poly.push_back(innerRadius > 0.0 ? center + d0 * innerRadius : center);
        for (size_t s = 0; s <= numSegments; ++s)
        {
          poly.push_back(
            stepEllipsePoint(b0 + (b1 - b0) * double(s) / double(numSegments)));
        }
        if (innerRadius > 0.0)
        {
          poly.push_back(center + d1 * innerRadius);
        }
        poly = clipToRect(poly, stepRectMin, stepRectMax);
      }
      builder.add(poly, bottom, top, step);
    }
  };

  const auto overlapOffsetMin = std::max(1.0, std::floor(TwoPi / delta) - 1.0);
  const auto layerMaxChunk =
    innerRadius > 0.0
      ? std::min(vm::Cd::half_pi(), std::max(delta, vm::Cd::pi() / 6.0))
      : vm::Cd::half_pi();

  for (size_t i = 0; i < numSteps; ++i)
  {
    const auto top = stairStepTop(bounds, params.stepHeight, i);
    const auto a0 = startAngle + sign * delta * double(i);

    if (
      params.buildMode == StairBuildMode::HorizontalLayers
      && params.shape != SpiralStepShape::RotatedBlocks)
    {
      const auto bottom =
        i == 0 ? bounds.min.z() : stairStepTop(bounds, params.stepHeight, i - 1);

      const auto sweep = std::min(TwoPi, double(numSteps - i) * delta);
      const auto a1 = a0 + sign * sweep;
      const auto lo = std::min(a0, a1);
      const auto hi = std::max(a0, a1);
      emitWedges(lo, hi, layerMaxChunk, bottom, top, i);
      continue;
    }

    auto lowerTurnTop = bounds.min.z();
    if (overlapOffsetMin <= double(i))
    {
      const auto offsetMin = size_t(overlapOffsetMin);
      const auto offsetMax = std::min(i, offsetMin + size_t{3});
      for (size_t offset = offsetMin; offset <= offsetMax; ++offset)
      {
        const auto j = i - offset;
        if (sectorsOverlap(i, j, delta))
        {
          lowerTurnTop =
            std::max(lowerTurnTop, stairStepTop(bounds, params.stepHeight, j));
        }
      }
    }

    const auto bottom = params.buildMode == StairBuildMode::Floating
                          ? std::max(lowerTurnTop, top - thickness)
                          : lowerTurnTop;

    const auto a1 = a0 + sign * delta;
    const auto lo = std::min(a0, a1);
    const auto hi = std::max(a0, a1);

    if (params.shape == SpiralStepShape::RotatedBlocks)
    {
      const auto mid = (lo + hi) / 2.0;
      const auto d = unit(mid);
      const auto n = vm::vec2d{-d.y(), d.x()};
      const auto halfWidth = std::min(
        stepRadius * std::tan(std::min(delta, vm::Cd::half_pi()) / 2.0),
        stepRadius / 2.0);
      const auto left = center + n * halfWidth;
      const auto right = center - n * halfWidth;
      const auto outer =
        buildEnclosure
          ? std::min(
              rayEllipseExit(left, d, center, stepHalfX, stepHalfY),
              rayEllipseExit(right, d, center, stepHalfX, stepHalfY))
          : std::min(
              rayExit(left, d, rectMin, rectMax), rayExit(right, d, rectMin, rectMax));
      const auto inner = std::max(0.0, params.innerRadius);
      if (outer - inner < StairMinFeature)
      {
        ++result.dropped;
        continue;
      }
      builder.add(
        {right + d * inner, right + d * outer, left + d * outer, left + d * inner},
        bottom,
        top,
        i);
      continue;
    }

    emitWedges(lo, hi, vm::Cd::half_pi(), bottom, top, i);
  }

  if (buildEnclosure)
  {
    const auto perimeterStrips = std::vector<Polygon>{
      rectPolygon(rectMin, vm::vec2d{rectMax.x(), stepRectMin.y()}),
      rectPolygon(vm::vec2d{rectMin.x(), stepRectMax.y()}, rectMax),
      rectPolygon(
        vm::vec2d{rectMin.x(), stepRectMin.y()},
        vm::vec2d{stepRectMin.x(), stepRectMax.y()}),
      rectPolygon(
        vm::vec2d{stepRectMax.x(), stepRectMin.y()},
        vm::vec2d{rectMax.x(), stepRectMax.y()}),
    };

    const auto emitWallSector =
      [&](const double lo, const double hi, const double zBottom, const double zTop) {
        if (hi <= lo + 1e-6 || zTop <= zBottom + StairMinFeature - 1e-9)
        {
          return;
        }

        if (params.shape == SpiralStepShape::BoxWedges)
        {
          const auto numPieces =
            std::max(size_t{1}, size_t(std::ceil((hi - lo) / vm::Cd::half_pi() - 1e-9)));
          for (size_t k = 0; k < numPieces; ++k)
          {
            const auto b0 = lo + (hi - lo) * double(k) / double(numPieces);
            const auto b1 = lo + (hi - lo) * double(k + 1) / double(numPieces);
            const auto d0 = unit(b0);
            const auto d1 = unit(b1);
            for (const auto& strip : perimeterStrips)
            {
              auto poly = clipHalfPlane(strip, vm::vec2d{-d0.y(), d0.x()}, cross2(d0, center));
              poly = clipHalfPlane(poly, vm::vec2d{d1.y(), -d1.x()}, -cross2(d1, center));
              if (poly.size() >= 3u)
              {
                builder.addWall(poly, zBottom, zTop, numSteps);
              }
            }
          }
          return;
        }

        // Subdivide uniformly in eccentric anomaly t so every chord on the inner
        // ellipse shares the exact same secScale and stays tangent outside the ellipse
        // even on highly eccentric (non-square) stair boxes.
        const auto polarToEccentric = [&](const double b) {
          const auto turns = std::round(b / TwoPi);
          const auto rem = b - turns * TwoPi;
          auto t = std::atan2(stepHalfX * std::sin(rem), stepHalfY * std::cos(rem));
          if (t - rem > vm::Cd::pi())
          {
            t -= TwoPi;
          }
          else if (t - rem < -vm::Cd::pi())
          {
            t += TwoPi;
          }
          return turns * TwoPi + t;
        };
        const auto tLo = polarToEccentric(lo);
        const auto tHi = polarToEccentric(hi);
        const auto tSpan = tHi - tLo;
        if (tSpan <= 1e-6)
        {
          return;
        }

        auto maxTChunk = vm::Cd::pi() / 12.0; // <= 15 degrees in eccentric anomaly
        const auto maxInnerR = std::max(stepHalfX, stepHalfY);
        const auto maxRadialSag =
          std::min(0.25 * wallT, 0.5 * std::max(0.0, wallT - StairMinFeature));
        if (maxInnerR > 1e-6 && maxRadialSag > 1e-6)
        {
          while (
            maxTChunk > vm::Cd::pi() / 360.0
            && maxInnerR * (1.0 / std::cos(maxTChunk * 0.5) - 1.0) > maxRadialSag)
          {
            maxTChunk *= 0.5;
          }
        }

        const auto numPieces =
          std::max(size_t{1}, size_t(std::ceil(tSpan / maxTChunk - 1e-9)));
        const auto dt = tSpan / double(numPieces);
        const auto secScale =
          (dt < vm::Cd::pi() - 1e-6) ? (1.0 / std::cos(dt * 0.5)) : 1.0;

        for (size_t k = 0; k < numPieces; ++k)
        {
          const auto t0 = tLo + dt * double(k);
          const auto t1 = tLo + dt * double(k + 1);
          const auto b0 =
            (k == 0) ? lo : std::atan2(stepHalfY * std::sin(t0), stepHalfX * std::cos(t0));
          const auto b1 = (k + 1 == numPieces)
                            ? hi
                            : std::atan2(stepHalfY * std::sin(t1), stepHalfX * std::cos(t1));

          const auto rawI0 =
            center + vm::vec2d{stepHalfX * std::cos(t0), stepHalfY * std::sin(t0)};
          const auto rawI1 =
            center + vm::vec2d{stepHalfX * std::cos(t1), stepHalfY * std::sin(t1)};
          const auto o0 = outerEllipsePoint(b0);
          const auto o1 = outerEllipsePoint(b1);

          const auto clampInner = [&](const vm::vec2d& rawI, const vm::vec2d& outerPt) {
            const auto rel = rawI - center;
            const auto rawLen = vm::length(rel);
            const auto outLen = vm::length(outerPt - center);
            const auto scaledLen = rawLen * secScale;
            if (rawLen <= 1e-9)
            {
              return rawI;
            }
            const auto clampedLen =
              (scaledLen >= outLen - StairMinFeature)
                ? std::max(rawLen, outLen - StairMinFeature)
                : scaledLen;
            return center + rel * (clampedLen / rawLen);
          };

          const auto i0 = clampInner(rawI0, o0);
          const auto i1 = clampInner(rawI1, o1);
          builder.addWall({i0, o0, o1, i1}, zBottom, zTop, numSteps);
        }
      };

    if (turn <= TwoPi + 1e-6)
    {
      // Case 1: Single turn or partial turn -> leave step 0 (entry) and step numSteps-1 (exit) open
      if (numSteps >= 3u)
      {
        const auto a1 = startAngle + sign * delta;
        const auto aEnd = startAngle + sign * delta * double(numSteps - 1u);
        emitWallSector(
          std::min(a1, aEnd), std::max(a1, aEnd), bounds.min.z(), bounds.max.z());
      }
    }
    else
    {
      // Case 2: Multi-turn spiral -> wrap 360 deg with ground entry doorway and top exit opening
      auto stepAbove0 = numSteps - 1u;
      for (size_t j = 1u; j < numSteps; ++j)
      {
        if (sectorsOverlap(j, 0u, delta))
        {
          stepAbove0 = j;
          break;
        }
      }
      const auto entryDoorTop = std::clamp(
        stepAbove0 > 0u
          ? (params.buildMode == StairBuildMode::Floating
               ? std::max(
                   stairStepTop(bounds, params.stepHeight, 0u),
                   stairStepTop(bounds, params.stepHeight, stepAbove0) - thickness)
               : stairStepTop(bounds, params.stepHeight, stepAbove0 - 1u))
          : bounds.min.z(),
        bounds.min.z(),
        bounds.max.z());
      const auto exitFloor =
        numSteps >= 2u ? stairStepTop(bounds, params.stepHeight, numSteps - 2u)
                       : bounds.min.z();

      const auto entrySpan = std::min(delta, TwoPi);
      auto exitStart = std::fmod(turn - delta, TwoPi);
      if (exitStart < 0.0)
      {
        exitStart += TwoPi;
      }
      const auto exitSpan = std::min(delta, TwoPi);

      auto exitIntervals = std::vector<std::pair<double, double>>{};
      if (exitStart + exitSpan <= TwoPi + 1e-9)
      {
        exitIntervals.emplace_back(exitStart, std::min(TwoPi, exitStart + exitSpan));
      }
      else
      {
        exitIntervals.emplace_back(exitStart, TwoPi);
        exitIntervals.emplace_back(0.0, exitStart + exitSpan - TwoPi);
      }

      auto breaks = std::vector<double>{0.0, TwoPi, entrySpan};
      for (const auto& [es, ee] : exitIntervals)
      {
        breaks.push_back(es);
        breaks.push_back(ee);
      }
      std::sort(breaks.begin(), breaks.end());
      auto uniqBreaks = std::vector<double>{};
      for (const auto b : breaks)
      {
        if (uniqBreaks.empty() || b - uniqBreaks.back() > 1e-7)
        {
          uniqBreaks.push_back(b);
        }
      }

      for (size_t bi = 0u; bi + 1u < uniqBreaks.size(); ++bi)
      {
        const auto u0 = uniqBreaks[bi];
        const auto u1 = uniqBreaks[bi + 1u];
        if (u1 - u0 <= 1e-6)
        {
          continue;
        }
        const auto uMid = 0.5 * (u0 + u1);
        const bool inEntry = uMid < entrySpan;
        bool inExit = false;
        for (const auto& [es, ee] : exitIntervals)
        {
          if (uMid >= es && uMid <= ee)
          {
            inExit = true;
            break;
          }
        }

        const auto w0 = startAngle + sign * u0;
        const auto w1 = startAngle + sign * u1;
        const auto lo = std::min(w0, w1);
        const auto hi = std::max(w0, w1);

        if (!inEntry && !inExit)
        {
          emitWallSector(lo, hi, bounds.min.z(), bounds.max.z());
        }
        else if (inEntry && !inExit)
        {
          emitWallSector(lo, hi, entryDoorTop, bounds.max.z());
        }
        else if (!inEntry && inExit)
        {
          emitWallSector(lo, hi, bounds.min.z(), exitFloor);
        }
        else if (exitFloor > entryDoorTop + StairMinFeature)
        {
          emitWallSector(lo, hi, entryDoorTop, exitFloor);
        }
      }
    }
  }

  return result;
}

StairShapeResult makeAlienStairs(const vm::bbox3d& bounds, const AlienStairParams& params)
{
  auto result = StairShapeResult{};
  auto builder = Builder{result};

  const auto numSteps = stairStepCount(bounds, params.stepHeight);
  result.stepCount = numSteps;
  if (!hasUsableBounds(bounds))
  {
    result.dropped = result.stepCount;
    return result;
  }

  const auto axis = stairAxis(params.direction);
  const auto lateral = 1u - axis;
  const auto risePositive = isPositive(params.direction);
  const auto tipsPositive = params.tipsTowardPositive;

  const auto wallT =
    params.enclosed ? enclosureWallThickness(bounds.size()[lateral]) : 0.0;
  const auto buildEnclosure =
    params.enclosed && wallT >= StairMinFeature
    && (bounds.size()[lateral] - 2.0 * wallT) >= StairMinFeature;
  const auto stepLatMin =
    buildEnclosure ? (bounds.min[lateral] + wallT) : bounds.min[lateral];
  const auto stepLatMax =
    buildEnclosure ? (bounds.max[lateral] - wallT) : bounds.max[lateral];

  const auto length = bounds.size()[axis];
  const auto width = stepLatMax - stepLatMin;
  const auto halfWidth = width / 2.0;

  // the C may be at most so deep that every step keeps a tread of the minimum size
  const auto maxDepth = std::max(0.0, length - double(numSteps) * StairMinFeature);
  auto depth =
    halfWidth < StairMinFeature
      ? 0.0
      : std::min(std::clamp(params.depthPercent, 0.0, 100.0) / 100.0 * length, maxDepth);

  // fewer pieces if the outermost ones would be too narrow
  auto numSegments = depth > 0.0 ? std::max(size_t{2}, params.segments) : size_t{1};
  while (numSegments > 2
         && halfWidth * (1.0 - std::cos(vm::Cd::pi() / double(numSegments)))
              < StairMinFeature)
  {
    --numSegments;
  }

  const auto cMax = numSegments > 1 && numSegments % 2 == 1
                      ? std::cos(vm::Cd::pi() / (2.0 * double(numSegments)))
                      : 1.0;

  // a shallower C if the steepest piece of a step would be too thin across
  const auto thinnest = [&](const double d) {
    const auto treadDepth = (length - d) / double(numSteps);
    auto minTread = treadDepth;
    for (size_t j = 0; numSegments > 1 && j < numSegments; ++j)
    {
      const auto phi0 =
        -vm::Cd::half_pi() + vm::Cd::pi() * double(j) / double(numSegments);
      const auto phi1 =
        -vm::Cd::half_pi() + vm::Cd::pi() * double(j + 1) / double(numSegments);
      const auto dx = halfWidth * std::abs(std::sin(phi1) - std::sin(phi0));
      const auto df = d * std::abs(std::cos(phi1) - std::cos(phi0)) / cMax;
      minTread = std::min(minTread, treadDepth * dx / std::sqrt(dx * dx + df * df));
    }
    return minTread;
  };
  for (size_t attempt = 0; depth > 0.0 && attempt < 64
                           && thinnest(depth) < StairMinFeature + 1e-6;
       ++attempt)
  {
    depth = attempt + 1 == 64 ? 0.0 : depth * 0.85;
  }
  if (depth <= 0.0)
  {
    depth = 0.0;
    numSegments = 1;
  }

  // the C: lateral position (from -1 to 1) and offset along the axis toward the tips
  auto cu = std::vector<double>{};
  auto cf = std::vector<double>{};
  for (size_t j = 0; j <= numSegments; ++j)
  {
    if (numSegments == 1)
    {
      cu.push_back(j == 0 ? -1.0 : 1.0);
      cf.push_back(0.0);
      continue;
    }
    const auto phi =
      -vm::Cd::half_pi() + vm::Cd::pi() * double(j) / double(numSegments);
    cu.push_back(j == 0 ? -1.0 : j == numSegments ? 1.0 : std::sin(phi));
    const auto c = std::cos(phi);
    const auto normalized = j == 0 || j == numSegments ? 1.0
                            : std::abs(c - cMax) < 1e-12 ? 0.0
                                                         : std::max(0.0, 1.0 - c / cMax);
    cf.push_back(depth * normalized);
  }

  const auto tread = (length - depth) / double(numSteps);
  const auto thickness = std::max(StairMinFeature, params.thickness);

  const auto toPlan = [&](const double u, const double q) {
    auto p = vm::vec2d{};
    p[lateral] = std::clamp(stepLatMin + (u + 1.0) * halfWidth, stepLatMin, stepLatMax);
    p[axis] = std::clamp(
      tipsPositive ? bounds.min[axis] + q : bounds.max[axis] - q,
      bounds.min[axis],
      bounds.max[axis]);
    return p;
  };

  if (params.buildMode == StairBuildMode::HorizontalLayers)
  {
    for (size_t s = 0; s < numSteps; ++s)
    {
      const auto bottom =
        s == 0 ? bounds.min.z() : stairStepTop(bounds, params.stepHeight, s - 1);
      const auto top = stairStepTop(bounds, params.stepHeight, s);

      const auto gStart = risePositive == tipsPositive ? tread * double(s) : 0.0;
      const auto gEnd =
        risePositive == tipsPositive
          ? length - depth
          : (s == 0 ? length - depth : tread * double(numSteps - s));

      if (gEnd <= gStart + 1e-9)
      {
        result.dropped += numSegments;
        continue;
      }

      for (size_t j = 0; j < numSegments; ++j)
      {
        builder.add(
          {toPlan(cu[j], gStart + cf[j]),
           toPlan(cu[j + 1], gStart + cf[j + 1]),
           toPlan(cu[j + 1], gEnd + cf[j + 1]),
           toPlan(cu[j], gEnd + cf[j])},
          bottom,
          top,
          s);
      }
    }
  }
  else
  {
    for (size_t k = 0; k < numSteps; ++k)
    {
      const auto step = risePositive == tipsPositive ? k : numSteps - 1 - k;
      const auto top = stairStepTop(bounds, params.stepHeight, step);
      const auto bottom = params.buildMode == StairBuildMode::Floating
                            ? std::max(bounds.min.z(), top - thickness)
                            : bounds.min.z();
      const auto g0 = tread * double(k);
      const auto g1 = k + 1 == numSteps ? length - depth : tread * double(k + 1);
      for (size_t j = 0; j < numSegments; ++j)
      {
        builder.add(
          {toPlan(cu[j], g0 + cf[j]),
           toPlan(cu[j + 1], g0 + cf[j + 1]),
           toPlan(cu[j + 1], g1 + cf[j + 1]),
           toPlan(cu[j], g1 + cf[j])},
          bottom,
          top,
          step);
      }
    }
  }

  if (buildEnclosure)
  {
    emitLinearEnclosureWalls(builder, bounds, axis, lateral, wallT, numSteps);
  }

  return result;
}

} // namespace tb::mdl

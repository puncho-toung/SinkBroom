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

#include "mdl/PatchPrimitives.h"

#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/PatchUtils.h"

#include "vm/constants.h"
#include "vm/vec_ext.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace tb::mdl
{
namespace
{

constexpr double DefaultUvScale = 1.0 / 64.0;

vm::vec3d lerpVec(const vm::vec3d& a, const vm::vec3d& b, const double t)
{
  return (1.0 - t) * a + t * b;
}

vm::vec2d defaultPlanarUv(const vm::vec3d& pos, const vm::vec3d& uAxis, const vm::vec3d& vAxis)
{
  return vm::vec2d{vm::dot(pos, uAxis) * DefaultUvScale, vm::dot(pos, vAxis) * DefaultUvScale};
}

BezierPatch::Point makePatchPoint(
  const vm::vec3d& pos, const vm::vec2d& uv)
{
  return BezierPatch::Point{pos.x(), pos.y(), pos.z(), uv.x(), uv.y()};
}

/**
 * Builds an orthonormal right-handed frame {uAxis, vAxis, mainAxis} where
 * uAxis x vAxis == mainAxis.
 */
void axisBasis(
  const vm::axis::type axis,
  vm::vec3d& uAxis,
  vm::vec3d& vAxis,
  vm::vec3d& mainAxis)
{
  switch (axis)
  {
  case vm::axis::x:
    mainAxis = vm::vec3d{1, 0, 0};
    uAxis = vm::vec3d{0, 1, 0};
    vAxis = vm::vec3d{0, 0, 1};
    return;
  case vm::axis::y:
    mainAxis = vm::vec3d{0, 1, 0};
    uAxis = vm::vec3d{0, 0, 1};
    vAxis = vm::vec3d{1, 0, 0};
    return;
  case vm::axis::z:
    mainAxis = vm::vec3d{0, 0, 1};
    uAxis = vm::vec3d{1, 0, 0};
    vAxis = vm::vec3d{0, 1, 0};
    return;
  }
  mainAxis = vm::vec3d{0, 0, 1};
  uAxis = vm::vec3d{1, 0, 0};
  vAxis = vm::vec3d{0, 1, 0};
}

/**
 * Builds a bilinear BezierPatch from 4 corner positions.
 * Expected corner winding for outward normal = cross(c3 - c0, c1 - c0):
 *   c0 (row=0, col=0), c1 (row=0, col=last),
 *   c2 (row=last, col=last), c3 (row=last, col=0)
 */
BezierPatch makeBilinearPatch(
  const size_t rows,
  const size_t cols,
  const vm::vec3d& c0,
  const vm::vec3d& c1,
  const vm::vec3d& c2,
  const vm::vec3d& c3,
  const vm::vec3d& uUvAxis,
  const vm::vec3d& vUvAxis,
  const std::string& materialName)
{
  std::vector<BezierPatch::Point> cps;
  cps.reserve(rows * cols);
  for (size_t r = 0u; r < rows; ++r)
  {
    const double s = static_cast<double>(r) / static_cast<double>(rows - 1u);
    for (size_t c = 0u; c < cols; ++c)
    {
      const double t = static_cast<double>(c) / static_cast<double>(cols - 1u);
      const vm::vec3d pos =
        (1.0 - s) * (1.0 - t) * c0 + (1.0 - s) * t * c1 + s * t * c2 + s * (1.0 - t) * c3;
      cps.push_back(makePatchPoint(pos, defaultPlanarUv(pos, uUvAxis, vUvAxis)));
    }
  }
  return BezierPatch{rows, cols, std::move(cps), materialName};
}

void computePlaneUvAxes(const vm::vec3d& normal, vm::vec3d& uAxis, vm::vec3d& vAxis)
{
  const vm::vec3d n = vm::normalize(normal);
  const vm::vec3d ref =
    std::abs(n.z()) < 0.9 ? vm::vec3d{0, 0, 1} : vm::vec3d{0, 1, 0};
  uAxis = vm::normalize(vm::cross(ref, n));
  vAxis = vm::cross(n, uAxis);
}

/**
 * Circular cap patch where (row, col) runs linearly across [-1, 1]^2 mapped cleanly onto
 * the disk (square-to-disk mapping avoids degenerate pinched edges on the perimeter)
 * except outer perimeter sits on exact quadratic circle chords matching the tube at
 * matching angle segments. Here we use radial bilinear rings with quadratic perimeter
 * midpoints on outer corners for seamless disk coverage when rows=cols=ringCount.
 *
 * Simpler exact cap: fold perimeter points into a quad-like circular patch where u/v grid
 * is mapped over concentric quadratic ellipse/disk evaluation:
 * For cap normal = +capNormal, uDir x vDir = +capNormal.
 * rowDir = -vDir (t_y from +1 down to -1), colDir = +uDir (t_x from -1 to +1)
 * => cross(rowDir, colDir) = (-vDir) x (+uDir) = +(uDir x vDir) = +capNormal!
 */
BezierPatch makeDiskCapPatch(
  const size_t cols,
  const vm::vec3d& center,
  const vm::vec3d& uDir,
  const vm::vec3d& vDir,
  const double rx,
  const double ry,
  const vm::vec3d& uUvAxis,
  const vm::vec3d& vUvAxis,
  const std::string& materialName)
{
  // Build a clean 3xcols or rowsxcols radial fan-free disk patch by mapping the square
  // domain onto an elliptical disk with midpoint tangent compensation on perimeter edges.
  // Using rows = cols ensures symmetric resolution across both disk axes.
  const size_t n = normalizePatchGridSize(cols, 3u, 31u);
  std::vector<BezierPatch::Point> cps;
  cps.reserve(n * n);

  for (size_t r = 0u; r < n; ++r)
  {
    const double ty = 1.0 - 2.0 * (static_cast<double>(r) / static_cast<double>(n - 1u));
    for (size_t c = 0u; c < n; ++c)
    {
      const double tx = -1.0 + 2.0 * (static_cast<double>(c) / static_cast<double>(n - 1u));
      // Elliptical grid squircle mapping
      const double sx = tx * std::sqrt(std::max(0.0, 1.0 - 0.5 * ty * ty));
      const double sy = ty * std::sqrt(std::max(0.0, 1.0 - 0.5 * tx * tx));

      // Quadratic midpoint boost along perimeter edges (where max(|tx|, |ty|) == 1)
      const bool onPerim = (r == 0u || r + 1u == n || c == 0u || c + 1u == n);
      const bool isOddR = (r % 2u == 1u);
      const bool isOddC = (c % 2u == 1u);
      double radialScale = 1.0;
      if (onPerim && (isOddR != isOddC))
      {
        const size_t segs = (n - 1u) / 2u;
        const double deltaHalf = vm::Cd::pi() / (4.0 * static_cast<double>(segs));
        // Subtle boost along corner arcs
        radialScale = (2.0 - std::cos(deltaHalf)) * 0.5 + 0.5;
      }

      const vm::vec3d pos = center + uDir * (sx * rx * radialScale) + vDir * (sy * ry * radialScale);
      cps.push_back(makePatchPoint(pos, defaultPlanarUv(pos, uUvAxis, vUvAxis)));
    }
  }
  return BezierPatch{n, n, std::move(cps), materialName};
}

} // namespace

size_t normalizePatchGridSize(
  const size_t count, const size_t minOdd, const size_t maxOdd)
{
  const size_t lo = (minOdd < 3u) ? 3u : ((minOdd % 2u == 0u) ? minOdd + 1u : minOdd);
  const size_t hi = (maxOdd < lo) ? lo : ((maxOdd % 2u == 0u) ? maxOdd - 1u : maxOdd);
  size_t v = std::clamp(count, lo, hi);
  if (v % 2u == 0u)
  {
    v = (v + 1u <= hi) ? v + 1u : v - 1u;
  }
  return v;
}

Result<std::vector<BezierPatch>> createPatchSheet(
  const vm::bbox3d& bounds,
  const vm::axis::type axis,
  const size_t pointRowCount,
  const size_t pointColumnCount,
  const std::string& materialName)
{
  if (bounds.is_empty())
  {
    return Error{"Cannot create patch sheet from empty bounds"};
  }

  const size_t rows = normalizePatchGridSize(pointRowCount);
  const size_t cols = normalizePatchGridSize(pointColumnCount);

  vm::vec3d uAxis, vAxis, mainAxis;
  axisBasis(axis, uAxis, vAxis, mainAxis);

  const vm::vec3d center = bounds.center();
  const vm::vec3d half = bounds.size() * 0.5;
  const double hu = std::abs(vm::dot(half, uAxis));
  const double hv = std::abs(vm::dot(half, vAxis));

  // cross(c3 - c0, c1 - c0) = (-vAxis) x (+uAxis) = +mainAxis
  const vm::vec3d c0 = center - uAxis * hu + vAxis * hv;
  const vm::vec3d c1 = center + uAxis * hu + vAxis * hv;
  const vm::vec3d c2 = center + uAxis * hu - vAxis * hv;
  const vm::vec3d c3 = center - uAxis * hu - vAxis * hv;

  return std::vector{
    makeBilinearPatch(rows, cols, c0, c1, c2, c3, uAxis, vAxis, materialName)};
}

Result<std::vector<BezierPatch>> createPatchFromPolygon(
  const std::vector<vm::vec3d>& vertices,
  const vm::vec3d& normal,
  const size_t pointRowCount,
  const size_t pointColumnCount,
  const std::string& materialName)
{
  if (vertices.size() < 3u || vm::is_zero(normal, vm::Cd::almost_zero()))
  {
    return Error{"Polygon needs at least 3 vertices and a valid normal"};
  }

  const size_t rows = normalizePatchGridSize(pointRowCount);
  const size_t cols = normalizePatchGridSize(pointColumnCount);

  vm::vec3d uAxis, vAxis;
  computePlaneUvAxes(normal, uAxis, vAxis);
  const vm::vec3d unitN = vm::normalize(normal);

  // Order vertices consistently around polygon centroid so outward normal matches +unitN
  vm::vec3d centroid{0, 0, 0};
  for (const auto& p : vertices)
  {
    centroid = centroid + p;
  }
  centroid = centroid / static_cast<double>(vertices.size());

  std::vector<vm::vec3d> ordered = vertices;
  std::sort(ordered.begin(), ordered.end(), [&](const vm::vec3d& a, const vm::vec3d& b) {
    const double angA = std::atan2(vm::dot(a - centroid, vAxis), vm::dot(a - centroid, uAxis));
    const double angB = std::atan2(vm::dot(b - centroid, vAxis), vm::dot(b - centroid, uAxis));
    return angA < angB;
  });

  // In CCW around +unitN:
  // If we build makeBilinearPatch(c0, c1, c2, c3) with cross(c3 - c0, c1 - c0) == +unitN:
  // Note in CCW order v[0], v[1], v[2], v[3]: cross(v[1] - v[0], v[2] - v[0]) == +unitN,
  // so setting c0 = v[0], c1 = v[2], c2 = v[3], c3 = v[1]? Wait:
  // cross(c3 - c0, c1 - c0) = cross(v[1] - v[0], v[2] - v[0]) == +unitN!
  // Better yet: trace CW order v[0], v[N-1], ..., OR check cross(c3 - c0, c1 - c0):
  // In standard CW quad (v[0], v[3], v[2], v[1]): c0=v[0], c1=v[3], c2=v[2], c3=v[1] ->
  // rowDir = c3 - c0 = v[1] - v[0] (CCW edge), colDir = c1 - c0 = v[3] - v[0] (CW edge) ->
  // cross(rowDir, colDir) = +unitN!
  // Verify on unit square (0,0), (1,0), (1,1), (0,1) CCW:
  // c0=(0,0), c1=(0,1) [v3], c2=(1,1) [v2], c3=(1,0) [v1] ->
  // cross(c3-c0, c1-c0) = (1,0) x (0,1) = +Z! Exact!

  // Reverse so vertices are CW around +unitN for quad-strip decomposition matching makeBilinearPatch
  std::reverse(ordered.begin(), ordered.end());
  // Now ordered is CW around +unitN: for a quad (p0, p1, p2, p3) in CW:
  // c0 = p0, c1 = p1, c2 = p2, c3 = p3 -> cross(p3 - p0, p1 - p0) == +unitN!

  std::vector<BezierPatch> result;
  if (ordered.size() == 3u)
  {
    result.push_back(makeBilinearPatch(
      rows, cols, ordered[0], ordered[1], ordered[2], ordered[2], uAxis, vAxis, materialName));
    return result;
  }

  size_t lo = 0u;
  size_t hi = ordered.size() - 1u;
  // First quad: (0, 1, 2, 3) when n>=4, wait for CW strip alternating from ends:
  // Start with (0, 1, 2, 3) -> then remaining diagonal is (3, 0):
  result.push_back(makeBilinearPatch(
    rows, cols, ordered[0], ordered[1], ordered[2], ordered[3], uAxis, vAxis, materialName));
  lo = 3u;
  // Remaining vertices from lo+1 .. hi wrap around to ordered[0]
  size_t left = 0u; // goes backward: 0, n-1, n-2...
  size_t right = 3u;
  size_t prevLeft = 0u;
  size_t prevRight = 3u;
  size_t used = 4u;
  while (used < ordered.size())
  {
    const size_t nextLeft = (prevLeft == 0u) ? ordered.size() - 1u : prevLeft - 1u;
    const size_t nextRight = prevRight + 1u;
    if (nextLeft == nextRight)
    {
      // One odd vertex remaining: degenerate triangle patch closing diagonal (CW winding)
      result.push_back(makeBilinearPatch(
        rows,
        cols,
        ordered[prevRight],
        ordered[nextLeft],
        ordered[prevLeft],
        ordered[prevLeft],
        uAxis,
        vAxis,
        materialName));
      break;
    }
    else
    {
      result.push_back(makeBilinearPatch(
        rows,
        cols,
        ordered[nextLeft],
        ordered[prevLeft],
        ordered[prevRight],
        ordered[nextRight],
        uAxis,
        vAxis,
        materialName));
      prevLeft = nextLeft;
      prevRight = nextRight;
      used += 2u;
    }
  }

  (void)lo;
  (void)hi;
  (void)left;
  (void)right;
  return result;
}

Result<std::vector<BezierPatch>> createPatchCuboid(
  const vm::bbox3d& bounds,
  const size_t pointRowCount,
  const size_t pointColumnCount,
  const std::string& materialName)
{
  if (bounds.is_empty())
  {
    return Error{"Cannot create patch cuboid from empty bounds"};
  }

  const size_t rows = normalizePatchGridSize(pointRowCount);
  const size_t cols = normalizePatchGridSize(pointColumnCount);

  const vm::vec3d mn = bounds.min;
  const vm::vec3d mx = bounds.max;
  const vm::vec3d p000{mn.x(), mn.y(), mn.z()};
  const vm::vec3d p100{mx.x(), mn.y(), mn.z()};
  const vm::vec3d p110{mx.x(), mx.y(), mn.z()};
  const vm::vec3d p010{mn.x(), mx.y(), mn.z()};
  const vm::vec3d p001{mn.x(), mn.y(), mx.z()};
  const vm::vec3d p101{mx.x(), mn.y(), mx.z()};
  const vm::vec3d p111{mx.x(), mx.y(), mx.z()};
  const vm::vec3d p011{mn.x(), mx.y(), mx.z()};

  const vm::vec3d ux{1, 0, 0};
  const vm::vec3d uy{0, 1, 0};
  const vm::vec3d uz{0, 0, 1};

  std::vector<BezierPatch> patches;
  patches.reserve(6u);
  // +Z face: c3-c0 = -Y, c1-c0 = +X => (-Y)x(+X) = +Z
  patches.push_back(makeBilinearPatch(rows, cols, p011, p111, p101, p001, ux, uy, materialName));
  // -Z face: c3-c0 = +Y, c1-c0 = +X => (+Y)x(+X) = -Z
  patches.push_back(makeBilinearPatch(rows, cols, p000, p100, p110, p010, ux, uy, materialName));
  // +X face: c3-c0 = -Z, c1-c0 = +Y => (-Z)x(+Y) = +X
  patches.push_back(makeBilinearPatch(rows, cols, p101, p111, p110, p100, uy, uz, materialName));
  // -X face: c3-c0 = +Z, c1-c0 = +Y => (+Z)x(+Y) = -X
  patches.push_back(makeBilinearPatch(rows, cols, p000, p010, p011, p001, uy, uz, materialName));
  // +Y face: c3-c0 = -Z, c1-c0 = -X => (-Z)x(-X) = +Y
  patches.push_back(makeBilinearPatch(rows, cols, p111, p011, p010, p110, ux, uz, materialName));
  // -Y face: c3-c0 = +Z, c1-c0 = -X => (+Z)x(-X) = -Y
  patches.push_back(makeBilinearPatch(rows, cols, p100, p000, p001, p101, ux, uz, materialName));
  return patches;
}

Result<std::vector<BezierPatch>> createPatchCylinder(
  const vm::bbox3d& bounds,
  const vm::axis::type axis,
  const size_t pointRowCount,
  const size_t pointColumnCount,
  const bool hollow,
  const double thickness,
  const std::string& materialName)
{
  if (bounds.is_empty())
  {
    return Error{"Cannot create patch cylinder from empty bounds"};
  }

  const size_t rows = normalizePatchGridSize(pointRowCount);
  const size_t cols = normalizePatchGridSize(pointColumnCount, 9u, 31u);

  vm::vec3d uAxis, vAxis, mainAxis;
  axisBasis(axis, uAxis, vAxis, mainAxis);

  const vm::vec3d center = bounds.center();
  const vm::vec3d half = bounds.size() * 0.5;
  const double rx = std::abs(vm::dot(half, uAxis));
  const double ry = std::abs(vm::dot(half, vAxis));
  const double hz = std::abs(vm::dot(half, mainAxis));
  if (rx <= 1e-4 || ry <= 1e-4 || hz <= 1e-4)
  {
    return Error{"Cylinder bounds must have positive extent along all axes"};
  }

  const size_t segs = (cols - 1u) / 2u;
  const double stepAngle = vm::Cd::two_pi() / static_cast<double>(segs);
  const double midScale = 2.0 - std::cos(stepAngle * 0.5);

  const auto radialVec = [&](const size_t col, const double rU, const double rV) -> vm::vec3d {
    const double segIdx = static_cast<double>(col / 2u);
    if (col % 2u == 0u)
    {
      const double a = segIdx * stepAngle;
      return uAxis * (rU * std::cos(a)) + vAxis * (rV * std::sin(a));
    }
    const double a = (segIdx + 0.5) * stepAngle;
    return uAxis * (rU * midScale * std::cos(a)) + vAxis * (rV * midScale * std::sin(a));
  };

  auto buildTube = [&](const double rU, const double rV, const bool inward) {
    std::vector<BezierPatch::Point> cps;
    cps.reserve(rows * cols);
    for (size_t r = 0u; r < rows; ++r)
    {
      const double f = static_cast<double>(r) / static_cast<double>(rows - 1u);
      // Outer: max -> min (-mainAxis) so cross(rowDir, colDir) = +radial
      // Inner: min -> max (+mainAxis) so cross(rowDir, colDir) = -radial
      const double zOff = inward ? (-hz + 2.0 * hz * f) : (hz - 2.0 * hz * f);
      for (size_t c = 0u; c < cols; ++c)
      {
        const vm::vec3d rad = radialVec(c, rU, rV);
        const vm::vec3d pos = center + rad + mainAxis * zOff;
        const double uCoord =
          static_cast<double>(c) / static_cast<double>(cols - 1u) * 2.0 * std::max(rU, rV)
          * vm::Cd::pi() * DefaultUvScale;
        const double vCoord = (hz + zOff) * DefaultUvScale;
        cps.push_back(makePatchPoint(pos, vm::vec2d{uCoord, vCoord}));
      }
    }
    return BezierPatch{rows, cols, std::move(cps), materialName};
  };

  std::vector<BezierPatch> patches;
  patches.push_back(buildTube(rx, ry, false));

  if (!hollow)
  {
    // Top cap (+mainAxis)
    patches.push_back(makeDiskCapPatch(
      cols, center + mainAxis * hz, uAxis, vAxis, rx, ry, uAxis, vAxis, materialName));
    // Bottom cap (-mainAxis): swap uAxis -> -uAxis so (-vAxis)x(-uAxis) = -mainAxis
    patches.push_back(makeDiskCapPatch(
      cols, center - mainAxis * hz, -uAxis, vAxis, rx, ry, uAxis, vAxis, materialName));
  }
  else
  {
    const double maxT = std::max(0.5, std::min(rx, ry) - 0.5);
    const double clampedT = std::clamp(thickness, std::min(1.0, maxT), maxT);
    const double innerRx = std::max(0.5, rx - clampedT);
    const double innerRy = std::max(0.5, ry - clampedT);
    patches.push_back(buildTube(innerRx, innerRy, true));

    // Top annular ring (outer edge row=0 -> inner edge row=2)
    // Inner-to-outer row goes (+radial) vs outer-to-inner (-radial);
    // cross(-radial, +tangent) points +mainAxis!
    auto buildRing = [&](const double zOff, const bool bottom) {
      constexpr size_t ringRows = 3u;
      std::vector<BezierPatch::Point> cps;
      cps.reserve(ringRows * cols);
      for (size_t r = 0u; r < ringRows; ++r)
      {
        const double w = static_cast<double>(r) / static_cast<double>(ringRows - 1u);
        const double curRx = bottom ? vm::mix(innerRx, rx, w) : vm::mix(rx, innerRx, w);
        const double curRy = bottom ? vm::mix(innerRy, ry, w) : vm::mix(ry, innerRy, w);
        for (size_t c = 0u; c < cols; ++c)
        {
          const vm::vec3d pos = center + radialVec(c, curRx, curRy) + mainAxis * zOff;
          cps.push_back(makePatchPoint(pos, defaultPlanarUv(pos, uAxis, vAxis)));
        }
      }
      return BezierPatch{ringRows, cols, std::move(cps), materialName};
    };

    patches.push_back(buildRing(hz, false));
    patches.push_back(buildRing(-hz, true));
  }

  return patches;
}

Result<std::vector<BezierPatch>> createPatchCone(
  const vm::bbox3d& bounds,
  const vm::axis::type axis,
  const size_t pointRowCount,
  const size_t pointColumnCount,
  const std::string& materialName)
{
  if (bounds.is_empty())
  {
    return Error{"Cannot create patch cone from empty bounds"};
  }

  const size_t rows = normalizePatchGridSize(pointRowCount);
  const size_t cols = normalizePatchGridSize(pointColumnCount, 9u, 31u);

  vm::vec3d uAxis, vAxis, mainAxis;
  axisBasis(axis, uAxis, vAxis, mainAxis);

  const vm::vec3d center = bounds.center();
  const vm::vec3d half = bounds.size() * 0.5;
  const double rx = std::abs(vm::dot(half, uAxis));
  const double ry = std::abs(vm::dot(half, vAxis));
  const double hz = std::abs(vm::dot(half, mainAxis));
  if (rx <= 1e-4 || ry <= 1e-4 || hz <= 1e-4)
  {
    return Error{"Cone bounds must have positive extent along all axes"};
  }

  const size_t segs = (cols - 1u) / 2u;
  const double stepAngle = vm::Cd::two_pi() / static_cast<double>(segs);
  const double midScale = 2.0 - std::cos(stepAngle * 0.5);

  std::vector<BezierPatch::Point> cps;
  cps.reserve(rows * cols);
  for (size_t r = 0u; r < rows; ++r)
  {
    // r=0 is apex (+hz, radius=0), r=rows-1 is base (-hz, radius=1)
    // rowDir points downward & outward, colDir points +theta => outward cone normal!
    const double t = static_cast<double>(r) / static_cast<double>(rows - 1u);
    const double zOff = vm::mix(hz, -hz, t);
    const double curRx = rx * t;
    const double curRy = ry * t;

    for (size_t c = 0u; c < cols; ++c)
    {
      const double segIdx = static_cast<double>(c / 2u);
      double angle = 0.0;
      double sc = 1.0;
      if (c % 2u == 0u)
      {
        angle = segIdx * stepAngle;
      }
      else
      {
        angle = (segIdx + 0.5) * stepAngle;
        sc = midScale;
      }
      const vm::vec3d pos =
        center + uAxis * (curRx * sc * std::cos(angle))
        + vAxis * (curRy * sc * std::sin(angle)) + mainAxis * zOff;
      const double uCoord =
        static_cast<double>(c) / static_cast<double>(cols - 1u) * 2.0 * std::max(rx, ry)
        * vm::Cd::pi() * DefaultUvScale;
      const double vCoord = (hz - zOff) * DefaultUvScale;
      cps.push_back(makePatchPoint(pos, vm::vec2d{uCoord, vCoord}));
    }
  }

  std::vector<BezierPatch> patches;
  patches.push_back(BezierPatch{rows, cols, std::move(cps), materialName});
  // Bottom cap (-mainAxis)
  patches.push_back(makeDiskCapPatch(
    cols, center - mainAxis * hz, -uAxis, vAxis, rx, ry, uAxis, vAxis, materialName));
  return patches;
}

Result<std::vector<BezierPatch>> createPatchArch(
  const vm::bbox3d& bounds,
  const vm::axis::type axis,
  const size_t pointRowCount,
  const size_t pointColumnCount,
  const double thickness,
  const bool createSpandrel,
  const std::string& materialName)
{
  if (bounds.is_empty())
  {
    return Error{"Cannot create patch arch from empty bounds"};
  }

  const size_t rows = normalizePatchGridSize(pointRowCount);
  const size_t cols = normalizePatchGridSize(pointColumnCount, 5u, 31u);

  vm::vec3d uAxis, vAxis, depthAxis;
  axisBasis(axis, uAxis, vAxis, depthAxis);

  const vm::vec3d center = bounds.center();
  const vm::vec3d half = bounds.size() * 0.5;
  const double rx = std::abs(vm::dot(half, uAxis));
  const double ry = std::abs(vm::dot(half, vAxis)); // full height is 2*ry; arch origin at bottom
  const double hz = std::abs(vm::dot(half, depthAxis));
  if (rx <= 1e-4 || ry <= 1e-4 || hz <= 1e-4)
  {
    return Error{"Arch bounds must have positive extent along all axes"};
  }

  const vm::vec3d archOrigin = center - vAxis * ry;
  const double maxT = std::max(0.5, std::min(rx, 2.0 * ry) - 0.5);
  const double clampedT = std::clamp(thickness, std::min(1.0, maxT), maxT);
  const double innerRx = std::max(0.5, rx - clampedT);
  const double innerRy = std::max(0.5, 2.0 * ry - clampedT);

  const size_t segs = (cols - 1u) / 2u;
  const double stepAngle = vm::Cd::pi() / static_cast<double>(segs);
  const double midScale = 2.0 - std::cos(stepAngle * 0.5);

  const auto arcPos = [&](const size_t col, const double aRx, const double aRy) {
    const double segIdx = static_cast<double>(col / 2u);
    double a = 0.0;
    double sc = 1.0;
    if (col % 2u == 0u)
    {
      a = vm::Cd::pi() - segIdx * stepAngle;
    }
    else
    {
      a = vm::Cd::pi() - (segIdx + 0.5) * stepAngle;
      sc = midScale;
    }
    return archOrigin + uAxis * (aRx * sc * std::cos(a)) + vAxis * (aRy * sc * std::sin(a));
  };

  // Evaluate outer boundary (either outer ellipse or bounds box for spandrel)
  const auto spandrelOuterPos = [&](const size_t col) {
    const double t = static_cast<double>(col) / static_cast<double>(cols - 1u);
    const vm::vec3d topLeft = archOrigin - uAxis * rx + vAxis * (2.0 * ry);
    const vm::vec3d topRight = archOrigin + uAxis * rx + vAxis * (2.0 * ry);
    const vm::vec3d botLeft = archOrigin - uAxis * rx;
    const vm::vec3d botRight = archOrigin + uAxis * rx;
    if (t < 0.25)
    {
      return lerpVec(botLeft, topLeft, t / 0.25);
    }
    if (t <= 0.75)
    {
      return lerpVec(topLeft, topRight, (t - 0.25) / 0.5);
    }
    return lerpVec(topRight, botRight, (t - 0.75) / 0.25);
  };

  auto outerAt = [&](const size_t col) {
    return createSpandrel ? spandrelOuterPos(col) : arcPos(col, rx, 2.0 * ry);
  };

  std::vector<BezierPatch> patches;
  // 1. Inner vault shell (normal faces down/inward toward arch center):
  // col runs PI->0 (moving left->right along +uAxis), so row must run +hz -> -hz (-depthAxis)
  // check: (-depthAxis) x (+uAxis) = -vAxis (inward/downward!)
  {
    std::vector<BezierPatch::Point> cps;
    cps.reserve(rows * cols);
    for (size_t r = 0u; r < rows; ++r)
    {
      const double f = static_cast<double>(r) / static_cast<double>(rows - 1u);
      const double zOff = vm::mix(hz, -hz, f);
      for (size_t c = 0u; c < cols; ++c)
      {
        const vm::vec3d pos = arcPos(c, innerRx, innerRy) + depthAxis * zOff;
        cps.push_back(makePatchPoint(pos, defaultPlanarUv(pos, uAxis, depthAxis)));
      }
    }
    patches.emplace_back(rows, cols, std::move(cps), materialName);
  }

  // 2. Outer shell (normal faces outward/upward): row -hz -> +hz (+depthAxis)
  {
    std::vector<BezierPatch::Point> cps;
    cps.reserve(rows * cols);
    for (size_t r = 0u; r < rows; ++r)
    {
      const double f = static_cast<double>(r) / static_cast<double>(rows - 1u);
      const double zOff = vm::mix(-hz, hz, f);
      for (size_t c = 0u; c < cols; ++c)
      {
        const vm::vec3d pos = outerAt(c) + depthAxis * zOff;
        cps.push_back(makePatchPoint(pos, defaultPlanarUv(pos, uAxis, depthAxis)));
      }
    }
    patches.emplace_back(rows, cols, std::move(cps), materialName);
  }

  // 3 & 4. Front (+depthAxis) and Back (-depthAxis) arched faces
  auto makeEndFace = [&](const double zOff, const bool front) {
    constexpr size_t radialRows = 3u;
    std::vector<BezierPatch::Point> cps;
    cps.reserve(radialRows * cols);
    for (size_t r = 0u; r < radialRows; ++r)
    {
      const double f = static_cast<double>(r) / static_cast<double>(radialRows - 1u);
      for (size_t c = 0u; c < cols; ++c)
      {
        const vm::vec3d pOut = outerAt(c);
        const vm::vec3d pIn = arcPos(c, innerRx, innerRy);
        // Front (+depthAxis): row goes outer->inner (-vAxis), col goes left->right (+uAxis)
        // => (-vAxis) x (+uAxis) = +depthAxis!
        const vm::vec3d p = front ? lerpVec(pOut, pIn, f) : lerpVec(pIn, pOut, f);
        const vm::vec3d pos = p + depthAxis * zOff;
        cps.push_back(makePatchPoint(pos, defaultPlanarUv(pos, uAxis, vAxis)));
      }
    }
    return BezierPatch{radialRows, cols, std::move(cps), materialName};
  };
  patches.push_back(makeEndFace(hz, true));
  patches.push_back(makeEndFace(-hz, false));

  // 5 & 6. Left & right base foot caps (bottom at y = 0, normal -vAxis)
  const vm::vec3d bLOut = archOrigin - uAxis * rx;
  const vm::vec3d bLIn = archOrigin - uAxis * innerRx;
  const vm::vec3d bROut = archOrigin + uAxis * rx;
  const vm::vec3d bRIn = archOrigin + uAxis * innerRx;
  // c3-c0 = +depthAxis, c1-c0 = +uAxis => depth x u = +vAxis; flip u for -vAxis!
  patches.push_back(makeBilinearPatch(
    3u,
    3u,
    bLIn - depthAxis * hz,
    bLOut - depthAxis * hz,
    bLOut + depthAxis * hz,
    bLIn + depthAxis * hz,
    uAxis,
    depthAxis,
    materialName));
  patches.push_back(makeBilinearPatch(
    3u,
    3u,
    bROut - depthAxis * hz,
    bRIn - depthAxis * hz,
    bRIn + depthAxis * hz,
    bROut + depthAxis * hz,
    uAxis,
    depthAxis,
    materialName));

  return patches;
}

Result<std::vector<BezierPatch>> createPatchUvSphere(
  const vm::bbox3d& bounds,
  const vm::axis::type axis,
  const size_t pointRowCount,
  const size_t pointColumnCount,
  const std::string& materialName)
{
  if (bounds.is_empty())
  {
    return Error{"Cannot create patch sphere from empty bounds"};
  }

  const size_t hemiRows = normalizePatchGridSize(pointRowCount, 3u, 31u);
  const size_t cols = normalizePatchGridSize(pointColumnCount, 9u, 31u);

  vm::vec3d uAxis, vAxis, mainAxis;
  axisBasis(axis, uAxis, vAxis, mainAxis);

  const vm::vec3d center = bounds.center();
  const vm::vec3d half = bounds.size() * 0.5;
  const double rx = std::abs(vm::dot(half, uAxis));
  const double ry = std::abs(vm::dot(half, vAxis));
  const double rz = std::abs(vm::dot(half, mainAxis));
  if (rx <= 1e-4 || ry <= 1e-4 || rz <= 1e-4)
  {
    return Error{"Sphere bounds must have positive extent along all axes"};
  }

  const size_t latSegs = (hemiRows - 1u) / 2u;
  const size_t lonSegs = (cols - 1u) / 2u;
  const double stepPhi = (vm::Cd::pi() * 0.5) / static_cast<double>(latSegs);
  const double stepTheta = vm::Cd::two_pi() / static_cast<double>(lonSegs);
  const double midPhiScale = 2.0 - std::cos(stepPhi * 0.5);
  const double midThetaScale = 2.0 - std::cos(stepTheta * 0.5);

  const auto buildHemisphere = [&](const double phiStart, const double vBase) {
    std::vector<BezierPatch::Point> cps;
    cps.reserve(hemiRows * cols);
    for (size_t r = 0u; r < hemiRows; ++r)
    {
      const double latIdx = static_cast<double>(r / 2u);
      double phi = 0.0;
      double pScale = 1.0;
      if (r % 2u == 0u)
      {
        phi = phiStart + latIdx * stepPhi;
      }
      else
      {
        phi = phiStart + (latIdx + 0.5) * stepPhi;
        pScale = midPhiScale;
      }
      const double sinPhi = std::sin(phi) * pScale;
      const double cosPhi = std::cos(phi) * pScale;

      for (size_t c = 0u; c < cols; ++c)
      {
        const double lonIdx = static_cast<double>(c / 2u);
        double theta = 0.0;
        double tScale = 1.0;
        if (c % 2u == 0u)
        {
          theta = lonIdx * stepTheta;
        }
        else
        {
          theta = (lonIdx + 0.5) * stepTheta;
          tScale = midThetaScale;
        }

        const vm::vec3d pos =
          center + uAxis * (rx * sinPhi * tScale * std::cos(theta))
          + vAxis * (ry * sinPhi * tScale * std::sin(theta)) + mainAxis * (rz * cosPhi);
        const double uCoord =
          static_cast<double>(c) / static_cast<double>(cols - 1u) * 2.0 * std::max(rx, ry)
          * vm::Cd::pi() * DefaultUvScale;
        const double vCoord =
          (vBase + 0.5 * (static_cast<double>(r) / static_cast<double>(hemiRows - 1u))) * rz
          * vm::Cd::pi() * DefaultUvScale;
        cps.push_back(makePatchPoint(pos, vm::vec2d{uCoord, vCoord}));
      }
    }
    return BezierPatch{hemiRows, cols, std::move(cps), materialName};
  };

  std::vector<BezierPatch> patches;
  patches.reserve(2u);
  patches.push_back(buildHemisphere(0.0, 0.0));
  patches.push_back(buildHemisphere(vm::Cd::pi() * 0.5, 0.5));
  return patches;
}

Result<std::vector<BezierPatch>> createPatchQuadSphere(
  const vm::bbox3d& bounds,
  const size_t pointRowCount,
  const size_t pointColumnCount,
  const std::string& materialName)
{
  if (bounds.is_empty())
  {
    return Error{"Cannot create patch quad sphere from empty bounds"};
  }

  const vm::vec3d center = bounds.center();
  const vm::vec3d half = bounds.size() * 0.5;
  if (half.x() <= 1e-4 || half.y() <= 1e-4 || half.z() <= 1e-4)
  {
    return Error{"Quad sphere bounds must have positive extent along all axes"};
  }

  const size_t n =
    normalizePatchGridSize(std::max(pointRowCount, pointColumnCount), 3u, 31u);

  const auto spherify = [](const vm::vec3d& c) {
    const double x2 = c.x() * c.x();
    const double y2 = c.y() * c.y();
    const double z2 = c.z() * c.z();
    return vm::vec3d{
      c.x() * std::sqrt(std::max(0.0, 1.0 - 0.5 * y2 - 0.5 * z2 + (y2 * z2) / 3.0)),
      c.y() * std::sqrt(std::max(0.0, 1.0 - 0.5 * z2 - 0.5 * x2 + (z2 * x2) / 3.0)),
      c.z() * std::sqrt(std::max(0.0, 1.0 - 0.5 * x2 - 0.5 * y2 + (x2 * y2) / 3.0)),
    };
  };

  struct CubeFaceFrame
  {
    vm::vec3d mainAxis;
    vm::vec3d uAxis;
    vm::vec3d vAxis;
  };
  static constexpr auto faceFrames = std::array<CubeFaceFrame, 6>{{
    {{0, 0, 1}, {1, 0, 0}, {0, -1, 0}},
    {{0, 0, -1}, {1, 0, 0}, {0, 1, 0}},
    {{1, 0, 0}, {0, 1, 0}, {0, 0, -1}},
    {{-1, 0, 0}, {0, -1, 0}, {0, 0, -1}},
    {{0, 1, 0}, {-1, 0, 0}, {0, 0, -1}},
    {{0, -1, 0}, {1, 0, 0}, {0, 0, -1}},
  }};

  std::vector<BezierPatch> patches;
  patches.reserve(6u);

  for (const auto& frame : faceFrames)
  {
    std::vector<vm::vec3d> surf(n * n);
    std::vector<vm::vec3d> ctrl(n * n);
    const auto idx = [n](const size_t r, const size_t c) { return r * n + c; };

    for (size_t r = 0u; r < n; ++r)
    {
      const double v = -1.0 + 2.0 * static_cast<double>(r) / static_cast<double>(n - 1u);
      for (size_t c = 0u; c < n; ++c)
      {
        const double u =
          -1.0 + 2.0 * static_cast<double>(c) / static_cast<double>(n - 1u);
        surf[idx(r, c)] =
          center + half * spherify(frame.mainAxis + frame.uAxis * u + frame.vAxis * v);
      }
    }

    // Pass 1: even row, even col corners
    for (size_t r = 0u; r < n; r += 2u)
    {
      for (size_t c = 0u; c < n; c += 2u)
      {
        ctrl[idx(r, c)] = surf[idx(r, c)];
      }
    }
    // Pass 2: horizontal edge midpoints (even row, odd col)
    for (size_t r = 0u; r < n; r += 2u)
    {
      for (size_t c = 1u; c < n; c += 2u)
      {
        ctrl[idx(r, c)] =
          2.0 * surf[idx(r, c)] - 0.5 * (ctrl[idx(r, c - 1u)] + ctrl[idx(r, c + 1u)]);
      }
    }
    // Pass 3: vertical edge midpoints (odd row, even col)
    for (size_t r = 1u; r < n; r += 2u)
    {
      for (size_t c = 0u; c < n; c += 2u)
      {
        ctrl[idx(r, c)] =
          2.0 * surf[idx(r, c)] - 0.5 * (ctrl[idx(r - 1u, c)] + ctrl[idx(r + 1u, c)]);
      }
    }
    // Pass 4: interior sub-surface centers (odd row, odd col)
    for (size_t r = 1u; r < n; r += 2u)
    {
      for (size_t c = 1u; c < n; c += 2u)
      {
        const vm::vec3d cornerSum = ctrl[idx(r - 1u, c - 1u)] + ctrl[idx(r - 1u, c + 1u)]
                                    + ctrl[idx(r + 1u, c - 1u)] + ctrl[idx(r + 1u, c + 1u)];
        const vm::vec3d edgeSum = ctrl[idx(r - 1u, c)] + ctrl[idx(r + 1u, c)]
                                  + ctrl[idx(r, c - 1u)] + ctrl[idx(r, c + 1u)];
        ctrl[idx(r, c)] = 4.0 * surf[idx(r, c)] - 0.25 * cornerSum - 0.5 * edgeSum;
      }
    }

    const double uLen = 2.0 * std::abs(vm::dot(half, frame.uAxis));
    const double vLen = 2.0 * std::abs(vm::dot(half, frame.vAxis));
    std::vector<BezierPatch::Point> cps;
    cps.reserve(n * n);
    for (size_t r = 0u; r < n; ++r)
    {
      const double vFrac = static_cast<double>(r) / static_cast<double>(n - 1u);
      for (size_t c = 0u; c < n; ++c)
      {
        const double uFrac = static_cast<double>(c) / static_cast<double>(n - 1u);
        cps.push_back(makePatchPoint(
          ctrl[idx(r, c)],
          vm::vec2d{uFrac * uLen * DefaultUvScale, vFrac * vLen * DefaultUvScale}));
      }
    }
    patches.emplace_back(n, n, std::move(cps), materialName);
  }

  return patches;
}

std::vector<BezierPatch> createPatchesFromBrushes(
  const std::vector<Brush>& brushes,
  const size_t pointRowCount,
  const size_t pointColumnCount)
{
  const size_t rows = normalizePatchGridSize(pointRowCount);
  const size_t cols = normalizePatchGridSize(pointColumnCount);
  std::vector<BezierPatch> patches;
  for (const auto& brush : brushes)
  {
    for (const auto& face : brush.faces())
    {
      auto facePatches = createPatch(face, rows, cols);
      patches.insert(
        patches.end(),
        std::make_move_iterator(facePatches.begin()),
        std::make_move_iterator(facePatches.end()));
    }
  }
  return patches;
}

} // namespace tb::mdl

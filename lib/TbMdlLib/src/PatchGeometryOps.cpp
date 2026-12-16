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

#include "mdl/PatchGeometryOps.h"

#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/PatchNode.h"
#include "mdl/PatchUtils.h"

#include "vm/intersection.h"
#include "vm/mat.h"
#include "vm/mat_ext.h"
#include "vm/scalar.h"
#include "vm/util.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>
#include <tuple>
#include <vector>

namespace tb::mdl
{
namespace
{

vm::vec3d snapVecToGrid(const vm::vec3d& p, const double gridStep)
{
  const double step = std::max(1e-3, gridStep);
  return vm::vec3d{
    std::round(p.x() / step) * step,
    std::round(p.y() / step) * step,
    std::round(p.z() / step) * step};
}

bool isFinitePoint(const vm::vec3d& p)
{
  return std::isfinite(p.x()) && std::isfinite(p.y()) && std::isfinite(p.z());
}

bool safeNormalValid(const vm::vec3d& n)
{
  return !vm::is_nan(n) && !vm::is_zero(n, 1e-6);
}

vm::vec3d safeNormalize(const vm::vec3d& v, const vm::vec3d& fallback = vm::vec3d{0, 0, 1})
{
  if (vm::is_nan(v) || vm::is_zero(v, 1e-6))
  {
    return fallback;
  }
  return vm::normalize(v);
}

vm::vec3d barycentricNormal(
  const vm::vec3d& hitPoint,
  const PatchGrid::Point& a,
  const PatchGrid::Point& b,
  const PatchGrid::Point& c,
  const vm::vec3d& fallbackNormal)
{
  const vm::vec3d v0 = b.position - a.position;
  const vm::vec3d v1 = c.position - a.position;
  const vm::vec3d v2 = hitPoint - a.position;

  const double d00 = vm::dot(v0, v0);
  const double d01 = vm::dot(v0, v1);
  const double d11 = vm::dot(v1, v1);
  const double d20 = vm::dot(v2, v0);
  const double d21 = vm::dot(v2, v1);
  const double denom = d00 * d11 - d01 * d01;
  if (std::abs(denom) <= 1e-12)
  {
    return fallbackNormal;
  }

  const double v = (d11 * d20 - d01 * d21) / denom;
  const double w = (d00 * d21 - d01 * d20) / denom;
  const double u = 1.0 - v - w;

  if (!safeNormalValid(a.normal) || !safeNormalValid(b.normal) || !safeNormalValid(c.normal))
  {
    return fallbackNormal;
  }

  const vm::vec3d blended = a.normal * u + b.normal * v + c.normal * w;
  return safeNormalize(blended, fallbackNormal);
}

bool isEdgeCollapsed(const BezierPatch& patch, const PatchEdgeSide side)
{
  constexpr double SeamEps = 1.0;
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();

  if (side == PatchEdgeSide::Top || side == PatchEdgeSide::Bottom)
  {
    const size_t row = (side == PatchEdgeSide::Top) ? 0u : (rows - 1u);
    const auto p0 = patch.controlPoint(row, 0u).xyz();
    for (size_t c = 1u; c < cols; ++c)
    {
      if (vm::distance(p0, patch.controlPoint(row, c).xyz()) > SeamEps)
      {
        return false;
      }
    }
    return true;
  }

  const size_t col = (side == PatchEdgeSide::Left) ? 0u : (cols - 1u);
  const auto p0 = patch.controlPoint(0u, col).xyz();
  for (size_t r = 1u; r < rows; ++r)
  {
    if (vm::distance(p0, patch.controlPoint(r, col).xyz()) > SeamEps)
    {
      return false;
    }
  }
  return true;
}

bool isSideClosed(const BezierPatch& patch, const PatchEdgeSide side)
{
  if (isEdgeCollapsed(patch, side))
  {
    return true;
  }

  constexpr double SeamEps = 1.0;
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();

  if (side == PatchEdgeSide::Top || side == PatchEdgeSide::Bottom)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      if (vm::distance(patch.controlPoint(0u, c).xyz(), patch.controlPoint(rows - 1u, c).xyz())
          > SeamEps)
      {
        return false;
      }
    }
    return true;
  }

  for (size_t r = 0u; r < rows; ++r)
  {
    if (vm::distance(patch.controlPoint(r, 0u).xyz(), patch.controlPoint(r, cols - 1u).xyz())
        > SeamEps)
    {
      return false;
    }
  }
  return true;
}

size_t edgeLength(const BezierPatch& patch, const PatchEdgeSide side)
{
  return (side == PatchEdgeSide::Top || side == PatchEdgeSide::Bottom)
           ? patch.pointColumnCount()
           : patch.pointRowCount();
}

const BezierPatch::Point& edgePointAt(
  const BezierPatch& patch, const PatchEdgeSide side, const size_t offsetFromEdge, const size_t i)
{
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  switch (side)
  {
  case PatchEdgeSide::Top:
    return patch.controlPoint(offsetFromEdge, i);
  case PatchEdgeSide::Bottom:
    return patch.controlPoint(rows - 1u - offsetFromEdge, i);
  case PatchEdgeSide::Left:
    return patch.controlPoint(i, offsetFromEdge);
  case PatchEdgeSide::Right:
    return patch.controlPoint(i, cols - 1u - offsetFromEdge);
  }
  return patch.controlPoint(0u, 0u);
}

vm::vec3d outwardTangentForIndex(
  const BezierPatch& patch,
  const PatchEdgeSide side,
  const size_t i,
  const vm::vec3d& fallback)
{
  const auto& pEdge = edgePointAt(patch, side, 0u, i).xyz();
  const auto& pAdj = edgePointAt(patch, side, 1u, i).xyz();
  if (vm::distance(pEdge, pAdj) > 1e-4)
  {
    return vm::normalize(pEdge - pAdj);
  }
  const auto& pTwo = edgePointAt(patch, side, 2u, i).xyz();
  if (vm::distance(pEdge, pTwo) > 1e-4)
  {
    return vm::normalize(pEdge - pTwo);
  }
  return fallback;
}

vm::vec3d averageOutwardTangent(const BezierPatch& patch, const PatchEdgeSide side)
{
  const size_t len = edgeLength(patch, side);
  vm::vec3d sum{0.0, 0.0, 0.0};
  for (size_t i = 0u; i < len; ++i)
  {
    const auto& pEdge = edgePointAt(patch, side, 0u, i).xyz();
    const auto& pAdj = edgePointAt(patch, side, 1u, i).xyz();
    if (vm::distance(pEdge, pAdj) > 1e-4)
    {
      sum = sum + vm::normalize(pEdge - pAdj);
    }
    else
    {
      const auto& pTwo = edgePointAt(patch, side, 2u, i).xyz();
      if (vm::distance(pEdge, pTwo) > 1e-4)
      {
        sum = sum + vm::normalize(pEdge - pTwo);
      }
    }
  }
  if (!vm::is_zero(sum, 1e-5))
  {
    return vm::normalize(sum);
  }

  // Fallback perpendicular to edge chord and dominant patch normal
  const vm::vec3d chord =
    edgePointAt(patch, side, 0u, len - 1u).xyz() - edgePointAt(patch, side, 0u, 0u).xyz();
  const vm::vec3d domN = patchDominantNormal(patch);
  const vm::vec3d cand = vm::cross(chord, domN);
  return safeNormalize(cand, vm::vec3d{1.0, 0.0, 0.0});
}

std::vector<vm::vec2d> computeStripUvDeltas(
  const BezierPatch& patch, const PatchEdgeSide side, const std::vector<double>& newLengths)
{
  const size_t len = edgeLength(patch, side);
  std::vector<vm::vec2d> out(len, vm::vec2d{0.0, 0.0});
  for (size_t i = 0u; i < len; ++i)
  {
    const auto& pEdge = edgePointAt(patch, side, 0u, i);
    const auto& pTwo = edgePointAt(patch, side, 2u, i);
    const vm::vec2d dUv = vm::vec2d{pEdge[3] - pTwo[3], pEdge[4] - pTwo[4]};
    const double stripLen = vm::distance(pEdge.xyz(), pTwo.xyz());
    if (stripLen > 1e-4)
    {
      out[i] = dUv * (newLengths[i] / stripLen);
    }
    else
    {
      out[i] = dUv;
    }
  }
  return out;
}

BezierPatch::Point makePatchPoint(const vm::vec3d& pos, const vm::vec2d& uv)
{
  return BezierPatch::Point{pos.x(), pos.y(), pos.z(), uv.x(), uv.y()};
}

BezierPatch prependOrAppendStrips(
  const BezierPatch& patch,
  const PatchEdgeSide side,
  const std::vector<std::vector<BezierPatch::Point>>& strips,
  const bool resetSubdivisions)
{
  // `strips` has `2 * K` slices ordered outward-most (0) -> nearest original edge (`strips.size() - 1`)
  const size_t oldR = patch.pointRowCount();
  const size_t oldC = patch.pointColumnCount();
  const size_t added = strips.size();

  size_t newR = oldR;
  size_t newC = oldC;
  if (side == PatchEdgeSide::Top || side == PatchEdgeSide::Bottom)
  {
    newR += added;
  }
  else
  {
    newC += added;
  }

  std::vector<BezierPatch::Point> pts(newR * newC);
  auto atNew = [&](const size_t r, const size_t c) -> BezierPatch::Point& {
    return pts[r * newC + c];
  };

  if (side == PatchEdgeSide::Top)
  {
    for (size_t s = 0u; s < added; ++s)
    {
      for (size_t c = 0u; c < oldC; ++c)
      {
        atNew(s, c) = strips[s][c];
      }
    }
    for (size_t r = 0u; r < oldR; ++r)
    {
      for (size_t c = 0u; c < oldC; ++c)
      {
        atNew(r + added, c) = patch.controlPoint(r, c);
      }
    }
  }
  else if (side == PatchEdgeSide::Bottom)
  {
    for (size_t r = 0u; r < oldR; ++r)
    {
      for (size_t c = 0u; c < oldC; ++c)
      {
        atNew(r, c) = patch.controlPoint(r, c);
      }
    }
    // strips[added - 1] is nearest original edge -> goes right at row oldR; strips[0] is outermost -> oldR + added - 1
    for (size_t s = 0u; s < added; ++s)
    {
      const auto& rowSlice = strips[added - 1u - s];
      for (size_t c = 0u; c < oldC; ++c)
      {
        atNew(oldR + s, c) = rowSlice[c];
      }
    }
  }
  else if (side == PatchEdgeSide::Left)
  {
    for (size_t r = 0u; r < oldR; ++r)
    {
      for (size_t s = 0u; s < added; ++s)
      {
        atNew(r, s) = strips[s][r];
      }
      for (size_t c = 0u; c < oldC; ++c)
      {
        atNew(r, c + added) = patch.controlPoint(r, c);
      }
    }
  }
  else // Right
  {
    for (size_t r = 0u; r < oldR; ++r)
    {
      for (size_t c = 0u; c < oldC; ++c)
      {
        atNew(r, c) = patch.controlPoint(r, c);
      }
      for (size_t s = 0u; s < added; ++s)
      {
        atNew(r, oldC + s) = strips[added - 1u - s][r];
      }
    }
  }

  return BezierPatch{
    newR,
    newC,
    std::move(pts),
    patch.materialName(),
    resetSubdivisions ? std::nullopt : patch.explicitSubdivisions()};
}

} // namespace

vm::vec3d evaluateCantileverBendPoint(const BendSpec& spec, const vm::vec3d& point)
{
  const double span = std::max(1.0, spec.spanLength);
  if (std::abs(spec.totalAngle) < 1e-6)
  {
    return point;
  }

  const vm::vec3d S = safeNormalize(spec.spineAxis, vm::vec3d{1, 0, 0});
  const vm::vec3d B = safeNormalize(spec.bendDir, vm::vec3d{0, 0, 1});
  const vm::vec3d H = safeNormalize(vm::cross(S, B), spec.hingeAxis);

  const vm::vec3d rel = point - spec.anchor;
  const double u = vm::dot(rel, S);
  const double v = vm::dot(rel, B);
  const double w = vm::dot(rel, H);

  const double uClamped = std::clamp(u, 0.0, span);
  const double s = uClamped / span;
  const double uExtra = u - uClamped;

  // θ(τ) = α * (2τ - τ²): zero angle at anchor τ=0, max displacement & zero curvature θ'(1)=0 at face τ=1.
  auto thetaAt = [&](const double tau) {
    return spec.totalAngle * (2.0 * tau - tau * tau);
  };

  constexpr int QuadratureSteps = 32;
  vm::vec3d spinePos = spec.anchor;
  if (s > 1e-9)
  {
    const double h = s / static_cast<double>(QuadratureSteps);
    for (int i = 0; i < QuadratureSteps; ++i)
    {
      const double tauMid = (static_cast<double>(i) + 0.5) * h;
      const double th = thetaAt(tauMid);
      const vm::vec3d tangent = S * std::cos(th) + B * std::sin(th);
      spinePos = spinePos + tangent * (span * h);
    }
  }

  const double thEnd = thetaAt(s);
  const vm::vec3d T = S * std::cos(thEnd) + B * std::sin(thEnd);
  const vm::vec3d N = -S * std::sin(thEnd) + B * std::cos(thEnd);

  return spinePos + T * uExtra + N * v + H * w;
}

std::optional<PatchSurfaceHit> pickPatchSurfaceClosest(
  const PatchNode& patchNode, const vm::ray3d& pickRay)
{
  const auto& grid = patchNode.grid();
  const size_t qRows = grid.quadRowCount();
  const size_t qCols = grid.quadColumnCount();

  std::optional<PatchSurfaceHit> best;
  double bestDist = std::numeric_limits<double>::max();

  auto checkTri = [&](
                    const PatchGrid::Point& a,
                    const PatchGrid::Point& b,
                    const PatchGrid::Point& c,
                    const vm::vec3d& geoNormal) {
    if (const auto dist = vm::intersect_ray_triangle(pickRay, a.position, b.position, c.position))
    {
      if (*dist < bestDist)
      {
        bestDist = *dist;
        const vm::vec3d hitPt = vm::point_at_distance(pickRay, *dist);
        vm::vec3d n = barycentricNormal(hitPt, a, b, c, geoNormal);
        if (vm::dot(n, pickRay.direction) > 0.0)
        {
          n = -n;
        }
        best = PatchSurfaceHit{*dist, hitPt, n};
      }
    }
  };

  for (size_t row = 0u; row < qRows; ++row)
  {
    for (size_t col = 0u; col < qCols; ++col)
    {
      const auto& v0 = grid.point(row, col);
      const auto& v1 = grid.point(row, col + 1u);
      const auto& v2 = grid.point(row + 1u, col + 1u);
      const auto& v3 = grid.point(row + 1u, col);

      const vm::vec3d geoN1 =
        safeNormalize(vm::cross(v2.position - v0.position, v1.position - v0.position), vm::vec3d{0, 0, 1});
      const vm::vec3d geoN2 =
        safeNormalize(vm::cross(v3.position - v0.position, v2.position - v0.position), geoN1);

      checkTri(v0, v1, v2, geoN1);
      checkTri(v2, v3, v0, geoN2);
    }
  }

  return best;
}

std::vector<PatchOuterEdgeInfo> openPatchOuterEdges(const PatchNode& patchNode)
{
  const auto& patch = patchNode.patch();
  // A tool internal: the bend and bevel tools take the polylines' middle point and build
  // strips from them, so they get dense even samples of the true Bezier curve (8 a
  // surface each way, what the display grid used to be), not the game's surface, which
  // the display grid now follows and which may be one quad a surface.
  const auto stepsPerSurface = size_t(1) << DefaultPatchGridSubdivisionsPerSurface;
  const size_t gRows = patch.surfaceRowCount() * stepsPerSurface + 1u;
  const size_t gCols = patch.surfaceColumnCount() * stepsPerSurface + 1u;
  const auto samples = patch.evaluate(DefaultPatchGridSubdivisionsPerSurface);
  const auto position = [&](const size_t row, const size_t col) {
    return samples[row * gCols + col].xyz();
  };

  std::vector<PatchOuterEdgeInfo> result;
  if (gRows < 2u || gCols < 2u)
  {
    return result;
  }

  const auto sides = {
    PatchEdgeSide::Top,
    PatchEdgeSide::Bottom,
    PatchEdgeSide::Left,
    PatchEdgeSide::Right};

  for (const auto side : sides)
  {
    if (isSideClosed(patch, side))
    {
      continue;
    }

    PatchOuterEdgeInfo info;
    info.side = side;
    info.avgOutwardTangent = averageOutwardTangent(patch, side);

    if (side == PatchEdgeSide::Top || side == PatchEdgeSide::Bottom)
    {
      const size_t rIdx = (side == PatchEdgeSide::Top) ? 0u : (gRows - 1u);
      info.polyline.reserve(gCols);
      for (size_t c = 0u; c < gCols; ++c)
      {
        info.polyline.push_back(position(rIdx, c));
      }
    }
    else
    {
      const size_t cIdx = (side == PatchEdgeSide::Left) ? 0u : (gCols - 1u);
      info.polyline.reserve(gRows);
      for (size_t r = 0u; r < gRows; ++r)
      {
        info.polyline.push_back(position(r, cIdx));
      }
    }

    result.push_back(std::move(info));
  }

  return result;
}

vm::vec3d patchDominantNormal(const BezierPatch& patch)
{
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  vm::vec3d accum{0.0, 0.0, 0.0};
  for (size_t r = 0u; r + 1u < rows; ++r)
  {
    for (size_t c = 0u; c + 1u < cols; ++c)
    {
      const auto& v00 = patch.controlPoint(r, c).xyz();
      const auto& v10 = patch.controlPoint(r + 1u, c).xyz();
      const auto& v01 = patch.controlPoint(r, c + 1u).xyz();
      accum = accum + vm::cross(v10 - v00, v01 - v00);
    }
  }
  return safeNormalize(accum, vm::vec3d{0.0, 0.0, 1.0});
}

Result<BezierPatch> extrudePatchOuterEdge(
  const BezierPatch& patch,
  const PatchEdgeSide side,
  const double distance,
  const bool snapToGrid,
  const double gridStep,
  const vm::bbox3d& worldBounds)
{
  if (distance <= 1e-4)
  {
    return Error{"Patch outer edge must be extruded outward"};
  }

  // Snap scalar extrusion distance rather than per-vertex XYZ so curved or diagonal
  // patch edges stay smooth instead of bending into a grid staircase.
  const double effectiveDistance =
    (snapToGrid && gridStep > 0.0) ? (std::round(distance / gridStep) * gridStep) : distance;
  if (effectiveDistance <= 1e-4)
  {
    return Error{"Extruded patch strip collapsed to zero length"};
  }

  const size_t len = edgeLength(patch, side);
  const vm::vec3d fallbackTan = averageOutwardTangent(patch, side);

  std::vector<vm::vec3d> newOuterPositions(len);
  std::vector<vm::vec3d> newMidPositions(len);
  std::vector<double> newLengths(len);
  double maxNewLen = 0.0;

  for (size_t i = 0u; i < len; ++i)
  {
    const vm::vec3d pEdge = edgePointAt(patch, side, 0u, i).xyz();
    const vm::vec3d uOut = outwardTangentForIndex(patch, side, i, fallbackTan);
    const vm::vec3d pOuter = pEdge + uOut * effectiveDistance;
    // Keep pMid strictly colinear between pEdge and pOuter to avoid quadratic seam kinks
    const vm::vec3d pMid = (pEdge + pOuter) * 0.5;
    if (!isFinitePoint(pOuter) || !worldBounds.contains(pOuter) || !isFinitePoint(pMid)
        || !worldBounds.contains(pMid))
    {
      return Error{"Extruded patch edge leaves world bounds"};
    }
    newOuterPositions[i] = pOuter;
    newMidPositions[i] = pMid;
    newLengths[i] = vm::distance(pEdge, pOuter);
    maxNewLen = std::max(maxNewLen, newLengths[i]);
  }

  if (maxNewLen < 1e-3)
  {
    return Error{"Extruded patch strip collapsed to zero length"};
  }

  const auto uvDeltas = computeStripUvDeltas(patch, side, newLengths);
  std::vector<std::vector<BezierPatch::Point>> strips(2u, std::vector<BezierPatch::Point>(len));
  for (size_t i = 0u; i < len; ++i)
  {
    const auto& pEdge = edgePointAt(patch, side, 0u, i);
    const vm::vec2d edgeUv{pEdge[3], pEdge[4]};
    strips[0][i] = makePatchPoint(newOuterPositions[i], edgeUv + uvDeltas[i]);
    strips[1][i] = makePatchPoint(newMidPositions[i], edgeUv + uvDeltas[i] * 0.5);
  }

  return prependOrAppendStrips(patch, side, strips, true);
}

Result<BezierPatch> bevelPatchEdge(
  const BezierPatch& patch,
  const PatchEdgeSide side,
  const int segments,
  const double radius,
  const bool snapToGrid,
  const double gridStep,
  const vm::bbox3d& worldBounds)
{
  const int segs = std::clamp(segments, 1, 16);
  const double effectiveR =
    snapToGrid ? std::max(std::max(1e-3, gridStep), std::round(radius / std::max(1e-3, gridStep)) * std::max(1e-3, gridStep))
               : std::max(1.0, radius);

  const size_t len = edgeLength(patch, side);
  const vm::vec3d fallbackTan = averageOutwardTangent(patch, side);
  const vm::vec3d patchN = patchDominantNormal(patch);

  // Build `segs` rounded quarter-turn quadratic sub-surface strips (total 2 * segs rows/cols)
  // curving cleanly from outward tangent toward -patchN over `effectiveR`.
  const size_t added = static_cast<size_t>(segs) * 2u;
  std::vector<std::vector<BezierPatch::Point>> strips(added, std::vector<BezierPatch::Point>(len));

  for (size_t i = 0u; i < len; ++i)
  {
    const auto& pEdge = edgePointAt(patch, side, 0u, i);
    const vm::vec3d p0 = pEdge.xyz();
    const vm::vec3d tOut = outwardTangentForIndex(patch, side, i, fallbackTan);
    const vm::vec3d bendDown = safeNormalize(-patchN, vm::vec3d{0, 0, -1});
    const vm::vec2d edgeUv{pEdge[3], pEdge[4]};

    const auto& pTwo = edgePointAt(patch, side, 2u, i);
    const vm::vec2d baseDUv{pEdge[3] - pTwo[3], pEdge[4] - pTwo[4]};
    const double baseLen = std::max(1.0, vm::distance(p0, pTwo.xyz()));

    // Arc center sits inside at p0 + bendDown * effectiveR
    const vm::vec3d center = p0 + bendDown * effectiveR;
    const double arcStepLen = (vm::Cd::half_pi() * effectiveR) / static_cast<double>(segs);
    const vm::vec2d uvPerSeg = baseDUv * (arcStepLen / baseLen);

    const double dAlpha = vm::Cd::half_pi() / static_cast<double>(segs);
    const double handleScale = 1.0 / std::cos(0.5 * dAlpha);
    for (int k = 0; k < segs; ++k)
    {
      const double aEnd = dAlpha * static_cast<double>(k + 1);
      const double aMid = dAlpha * (static_cast<double>(k) + 0.5);

      const vm::vec3d rawEnd = center + tOut * (effectiveR * std::sin(aEnd))
                               - bendDown * (effectiveR * std::cos(aEnd));
      const vm::vec3d rawMid = center + tOut * (effectiveR * handleScale * std::sin(aMid))
                               - bendDown * (effectiveR * handleScale * std::cos(aMid));

      const vm::vec3d qEnd = snapToGrid ? snapVecToGrid(rawEnd, gridStep) : rawEnd;
      const vm::vec3d qMid =
        snapToGrid
          ? (qEnd + (k == 0 ? p0 : (center + tOut * (effectiveR * std::sin(dAlpha * static_cast<double>(k)))
                                    - bendDown * (effectiveR * std::cos(dAlpha * static_cast<double>(k)))))) * 0.5
              + (rawMid - (rawEnd + (center + tOut * (effectiveR * std::sin(dAlpha * static_cast<double>(k)))
                                     - bendDown * (effectiveR * std::cos(dAlpha * static_cast<double>(k))))) * 0.5)
          : rawMid;
      if (!isFinitePoint(qEnd) || !worldBounds.contains(qEnd) || !isFinitePoint(qMid)
          || !worldBounds.contains(qMid))
      {
        return Error{"Beveled patch edge leaves world bounds"};
      }

      const size_t stripEndIdx = added - 1u - (static_cast<size_t>(k) * 2u + 1u);
      const size_t stripMidIdx = added - 1u - (static_cast<size_t>(k) * 2u);
      strips[stripEndIdx][i] =
        makePatchPoint(qEnd, edgeUv + uvPerSeg * static_cast<double>(k + 1));
      strips[stripMidIdx][i] =
        makePatchPoint(qMid, edgeUv + uvPerSeg * (static_cast<double>(k) + 0.5));
    }
  }

  return prependOrAppendStrips(patch, side, strips, true);
}

Result<BezierPatch> twistPatch(
  const BezierPatch& patch,
  const vm::vec3d& rawAxisDir,
  const vm::vec3d& pivot,
  const double minProj,
  const double maxProj,
  const double totalAngle,
  const bool centered,
  const bool snapToGrid,
  const double gridStep,
  const vm::bbox3d& worldBounds)
{
  if (std::abs(totalAngle) < 1e-6)
  {
    return patch;
  }

  const vm::vec3d axisVec = safeNormalize(rawAxisDir, vm::vec3d{0.0, 0.0, 1.0});
  const double span = std::max(1.0, maxProj - minProj);

  // Subdivide patch axes aligned with twist axis so large angles don't pinch quadratic curves
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  const size_t neededSpans = std::clamp<size_t>(
    static_cast<size_t>(std::ceil(std::abs(totalAngle) / (vm::Cd::pi() / 4.0))), 1u, 15u);
  const size_t minOdd = std::min<size_t>(31u, neededSpans * 2u + 1u);

  double rowAxisSpan = 0.0;
  for (size_t c = 0u; c < cols; ++c)
  {
    rowAxisSpan = std::max(
      rowAxisSpan,
      std::abs(vm::dot(
        patch.controlPoint(rows - 1u, c).xyz() - patch.controlPoint(0u, c).xyz(), axisVec)));
  }
  double colAxisSpan = 0.0;
  for (size_t r = 0u; r < rows; ++r)
  {
    colAxisSpan = std::max(
      colAxisSpan,
      std::abs(vm::dot(
        patch.controlPoint(r, cols - 1u).xyz() - patch.controlPoint(r, 0u).xyz(), axisVec)));
  }

  const size_t targetR = (rowAxisSpan > 1e-3 && rows < minOdd) ? minOdd : rows;
  const size_t targetC = (colAxisSpan > 1e-3 && cols < minOdd) ? minOdd : cols;
  BezierPatch working =
    (targetR != rows || targetC != cols) ? resamplePatch(patch, targetR, targetC) : patch;

  std::vector<BezierPatch::Point> newPts = working.controlPoints();
  for (auto& pt : newPts)
  {
    const double t = std::clamp((vm::dot(pt.xyz(), axisVec) - minProj) / span, 0.0, 1.0);
    const double ang = centered ? totalAngle * (t - 0.5) : totalAngle * t;
    const auto rot = vm::rotation_matrix(axisVec, ang);
    vm::vec3d p = pivot + rot * (pt.xyz() - pivot);
    if (snapToGrid)
    {
      p = snapVecToGrid(p, gridStep);
    }
    if (!isFinitePoint(p) || !worldBounds.contains(p))
    {
      return Error{"Twisted patch control point leaves world bounds"};
    }
    pt = makePatchPoint(p, vm::vec2d{pt[3], pt[4]});
  }

  return BezierPatch{
    working.pointRowCount(),
    working.pointColumnCount(),
    std::move(newPts),
    working.materialName(),
    working.explicitSubdivisions()};
}

Result<BezierPatch> twistPatch(
  const BezierPatch& patch,
  const size_t axisIdx,
  const vm::vec3d& pivot,
  const double minProj,
  const double maxProj,
  const double totalAngle,
  const bool centered,
  const bool snapToGrid,
  const double gridStep,
  const vm::bbox3d& worldBounds)
{
  const size_t ax = std::min<size_t>(axisIdx, 2u);
  vm::vec3d axisVec{0.0, 0.0, 0.0};
  axisVec[ax] = 1.0;
  return twistPatch(
    patch,
    axisVec,
    pivot,
    minProj,
    maxProj,
    totalAngle,
    centered,
    snapToGrid,
    gridStep,
    worldBounds);
}

Result<BezierPatch> bendPatch(
  const BezierPatch& patch,
  const BendSpec& spec,
  const bool snapToGrid,
  const double gridStep,
  const vm::bbox3d& worldBounds)
{
  if (std::abs(spec.totalAngle) < 1e-6)
  {
    return patch;
  }

  const vm::vec3d spineDir = safeNormalize(spec.spineAxis, vm::vec3d{1.0, 0.0, 0.0});
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  const size_t neededSpans = std::clamp<size_t>(
    static_cast<size_t>(std::ceil(std::abs(spec.totalAngle) / (vm::Cd::pi() / 4.0))), 1u, 15u);
  const size_t minOdd = std::min<size_t>(31u, neededSpans * 2u + 1u);

  double rowSpineSpan = 0.0;
  for (size_t c = 0u; c < cols; ++c)
  {
    rowSpineSpan = std::max(
      rowSpineSpan,
      std::abs(vm::dot(
        patch.controlPoint(rows - 1u, c).xyz() - patch.controlPoint(0u, c).xyz(), spineDir)));
  }
  double colSpineSpan = 0.0;
  for (size_t r = 0u; r < rows; ++r)
  {
    colSpineSpan = std::max(
      colSpineSpan,
      std::abs(vm::dot(
        patch.controlPoint(r, cols - 1u).xyz() - patch.controlPoint(r, 0u).xyz(), spineDir)));
  }

  const size_t targetR = (rowSpineSpan > 1e-3 && rows < minOdd) ? minOdd : rows;
  const size_t targetC = (colSpineSpan > 1e-3 && cols < minOdd) ? minOdd : cols;
  BezierPatch working =
    (targetR != rows || targetC != cols) ? resamplePatch(patch, targetR, targetC) : patch;

  std::vector<BezierPatch::Point> newPts = working.controlPoints();
  for (auto& pt : newPts)
  {
    vm::vec3d p = evaluateCantileverBendPoint(spec, pt.xyz());
    if (snapToGrid)
    {
      p = snapVecToGrid(p, gridStep);
    }
    if (!isFinitePoint(p) || !worldBounds.contains(p))
    {
      return Error{"Bent patch control point leaves world bounds"};
    }
    pt = makePatchPoint(p, vm::vec2d{pt[3], pt[4]});
  }

  return BezierPatch{
    working.pointRowCount(),
    working.pointColumnCount(),
    std::move(newPts),
    working.materialName(),
    working.explicitSubdivisions()};
}

Result<BezierPatch> insetPatchWithVolume(
  const BezierPatch& patch,
  const Brush& volumeBrush,
  const bool snapToGrid,
  const double gridStep,
  const vm::bbox3d& worldBounds)
{
  const vm::vec3d patchN = patchDominantNormal(patch);
  const vm::vec3d ref =
    std::abs(patchN.z()) < 0.9 ? vm::vec3d{0, 0, 1} : vm::vec3d{1, 0, 0};
  const vm::vec3d tang = vm::normalize(vm::cross(ref, patchN));
  const vm::vec3d bitang = vm::normalize(vm::cross(patchN, tang));

  double volMinT = std::numeric_limits<double>::max();
  double volMaxT = std::numeric_limits<double>::lowest();
  double volMinB = std::numeric_limits<double>::max();
  double volMaxB = std::numeric_limits<double>::lowest();
  double volMinN = std::numeric_limits<double>::max();
  double volMaxN = std::numeric_limits<double>::lowest();
  for (const auto* v : volumeBrush.vertices())
  {
    const auto& p = v->position();
    volMinT = std::min(volMinT, vm::dot(p, tang));
    volMaxT = std::max(volMaxT, vm::dot(p, tang));
    volMinB = std::min(volMinB, vm::dot(p, bitang));
    volMaxB = std::max(volMaxB, vm::dot(p, bitang));
    volMinN = std::min(volMinN, vm::dot(p, patchN));
    volMaxN = std::max(volMaxN, vm::dot(p, patchN));
  }

  double pMinT = std::numeric_limits<double>::max();
  double pMaxT = std::numeric_limits<double>::lowest();
  double pMinB = std::numeric_limits<double>::max();
  double pMaxB = std::numeric_limits<double>::lowest();
  for (const auto& pt : patch.controlPoints())
  {
    const auto& p = pt.xyz();
    pMinT = std::min(pMinT, vm::dot(p, tang));
    pMaxT = std::max(pMaxT, vm::dot(p, tang));
    pMinB = std::min(pMinB, vm::dot(p, bitang));
    pMaxB = std::max(pMaxB, vm::dot(p, bitang));
  }

  const double volSpanT = std::max(1.0, volMaxT - volMinT);
  const double volSpanB = std::max(1.0, volMaxB - volMinB);
  const double patchSpanT = std::max(1.0, pMaxT - pMinT);
  const double patchSpanB = std::max(1.0, pMaxB - pMinB);

  auto toOddRes = [](const size_t orig, const double patchSpan, const double volSpan) {
    const size_t wanted =
      static_cast<size_t>(std::ceil((patchSpan / volSpan) * 2.0)) * 2u + 1u;
    const size_t oddWanted = (wanted % 2u == 0u) ? (wanted + 1u) : wanted;
    return std::clamp<size_t>(std::max<size_t>({orig, 5u, oddWanted}), 5u, 17u);
  };

  const size_t targetR = toOddRes(patch.pointRowCount(), patchSpanB, volSpanB);
  const size_t targetC = toOddRes(patch.pointColumnCount(), patchSpanT, volSpanT);
  BezierPatch working =
    (targetR != patch.pointRowCount() || targetC != patch.pointColumnCount())
      ? resamplePatch(patch, targetR, targetC)
      : patch;

  const size_t rows = working.pointRowCount();
  const size_t cols = working.pointColumnCount();
  const auto& origPts = working.controlPoints();

  // Measure original per-axis UV density (UV units per world unit) before recessing
  vm::vec2d colUvSum{0.0, 0.0};
  double colWorldSum = 0.0;
  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c + 1u < cols; ++c)
    {
      const auto& a = origPts[r * cols + c];
      const auto& b = origPts[r * cols + c + 1u];
      const double dist = vm::distance(b.xyz(), a.xyz());
      if (dist > 1e-4)
      {
        colUvSum = colUvSum + (vm::vec2d{b[3], b[4]} - vm::vec2d{a[3], a[4]});
        colWorldSum += dist;
      }
    }
  }
  const vm::vec2d dUvPerWorldCol =
    colWorldSum > 1e-4 ? (colUvSum / colWorldSum) : vm::vec2d{0.0, 0.0};

  vm::vec2d rowUvSum{0.0, 0.0};
  double rowWorldSum = 0.0;
  for (size_t r = 0u; r + 1u < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      const auto& a = origPts[r * cols + c];
      const auto& b = origPts[(r + 1u) * cols + c];
      const double dist = vm::distance(b.xyz(), a.xyz());
      if (dist > 1e-4)
      {
        rowUvSum = rowUvSum + (vm::vec2d{b[3], b[4]} - vm::vec2d{a[3], a[4]});
        rowWorldSum += dist;
      }
    }
  }
  const vm::vec2d dUvPerWorldRow =
    rowWorldSum > 1e-4 ? (rowUvSum / rowWorldSum) : vm::vec2d{0.0, 0.0};

  std::vector<BezierPatch::Point> newPts = origPts;
  std::vector<bool> movedMask(rows * cols, false);
  bool anyMoved = false;
  for (size_t idx = 0u; idx < newPts.size(); ++idx)
  {
    auto& pt = newPts[idx];
    const vm::vec3d p = pt.xyz();
    const double w = vm::dot(p, patchN);
    if (w < volMinN - 1e-3 || w > volMaxN + std::max(16.0, gridStep))
    {
      continue;
    }

    // Check against actual volume side faces so sculpted/rotated subtraction volumes match
    bool insideLateral = true;
    for (const auto& face : volumeBrush.faces())
    {
      if (std::abs(vm::dot(face.normal(), patchN)) >= 0.85)
      {
        continue;
      }
      if (face.boundary().point_distance(p) > 1e-2)
      {
        insideLateral = false;
        break;
      }
    }

    if (insideLateral)
    {
      // Push to the recessed floor of the subtraction volume along patchN
      vm::vec3d target = p + patchN * (volMinN - w);
      if (snapToGrid)
      {
        target = snapVecToGrid(target, gridStep);
      }
      if (!isFinitePoint(target) || !worldBounds.contains(target))
      {
        return Error{"Inset patch control point leaves world bounds"};
      }
      if (vm::distance(target, p) > 1e-4)
      {
        pt = makePatchPoint(target, vm::vec2d{pt[3], pt[4]});
        movedMask[idx] = true;
        anyMoved = true;
      }
    }
  }

  if (!anyMoved)
  {
    return Error{"Inset volume does not intersect patch"};
  }

  // Preserve original texel density along recessed walls while keeping non-recessed
  // control points' UVs completely unchanged.
  std::vector<vm::vec2d> uvOffsets(rows * cols, vm::vec2d{0.0, 0.0});
  for (size_t r = 0u; r < rows; ++r)
  {
    size_t c = 0u;
    while (c < cols)
    {
      if (!movedMask[r * cols + c])
      {
        ++c;
        continue;
      }
      const size_t cStart = c;
      while (c < cols && movedMask[r * cols + c])
      {
        ++c;
      }
      const size_t cEnd = c - 1u;

      if (cStart > 0u && cEnd == cols - 1u)
      {
        const double oldSpan =
          vm::distance(origPts[r * cols + cStart].xyz(), origPts[r * cols + cStart - 1u].xyz());
        const double newSpan =
          vm::distance(newPts[r * cols + cStart].xyz(), newPts[r * cols + cStart - 1u].xyz());
        const double extra = std::max(0.0, newSpan - oldSpan);
        for (size_t k = cStart; k <= cEnd; ++k)
        {
          uvOffsets[r * cols + k] = uvOffsets[r * cols + k] + dUvPerWorldCol * extra;
        }
      }
      else if (cStart == 0u && cEnd + 1u < cols)
      {
        const double oldSpan =
          vm::distance(origPts[r * cols + cEnd + 1u].xyz(), origPts[r * cols + cEnd].xyz());
        const double newSpan =
          vm::distance(newPts[r * cols + cEnd + 1u].xyz(), newPts[r * cols + cEnd].xyz());
        const double extra = std::max(0.0, newSpan - oldSpan);
        for (size_t k = cStart; k <= cEnd; ++k)
        {
          uvOffsets[r * cols + k] = uvOffsets[r * cols + k] - dUvPerWorldCol * extra;
        }
      }
    }
  }

  for (size_t c = 0u; c < cols; ++c)
  {
    size_t r = 0u;
    while (r < rows)
    {
      if (!movedMask[r * cols + c])
      {
        ++r;
        continue;
      }
      const size_t rStart = r;
      while (r < rows && movedMask[r * cols + c])
      {
        ++r;
      }
      const size_t rEnd = r - 1u;

      if (rStart > 0u && rEnd == rows - 1u)
      {
        const double oldSpan =
          vm::distance(origPts[rStart * cols + c].xyz(), origPts[(rStart - 1u) * cols + c].xyz());
        const double newSpan =
          vm::distance(newPts[rStart * cols + c].xyz(), newPts[(rStart - 1u) * cols + c].xyz());
        const double extra = std::max(0.0, newSpan - oldSpan);
        for (size_t k = rStart; k <= rEnd; ++k)
        {
          uvOffsets[k * cols + c] = uvOffsets[k * cols + c] + dUvPerWorldRow * extra;
        }
      }
      else if (rStart == 0u && rEnd + 1u < rows)
      {
        const double oldSpan =
          vm::distance(origPts[(rEnd + 1u) * cols + c].xyz(), origPts[rEnd * cols + c].xyz());
        const double newSpan =
          vm::distance(newPts[(rEnd + 1u) * cols + c].xyz(), newPts[rEnd * cols + c].xyz());
        const double extra = std::max(0.0, newSpan - oldSpan);
        for (size_t k = rStart; k <= rEnd; ++k)
        {
          uvOffsets[k * cols + c] = uvOffsets[k * cols + c] - dUvPerWorldRow * extra;
        }
      }
    }
  }

  for (size_t idx = 0u; idx < newPts.size(); ++idx)
  {
    if (movedMask[idx])
    {
      const vm::vec2d uv = vm::vec2d{newPts[idx][3], newPts[idx][4]} + uvOffsets[idx];
      newPts[idx] = makePatchPoint(newPts[idx].xyz(), uv);
    }
  }

  auto result = BezierPatch{
    working.pointRowCount(),
    working.pointColumnCount(),
    std::move(newPts),
    working.materialName(),
    working.explicitSubdivisions()};
  result.setMaterial(const_cast<gl::Material*>(patch.material()));
  return result;
}

BezierPatch snapPatchControlPointsToGrid(const BezierPatch& patch, const double gridStep)
{
  std::vector<BezierPatch::Point> newPts = patch.controlPoints();
  for (auto& pt : newPts)
  {
    const vm::vec3d snapped = snapVecToGrid(pt.xyz(), gridStep);
    pt = makePatchPoint(snapped, vm::vec2d{pt[3], pt[4]});
  }
  return BezierPatch{
    patch.pointRowCount(),
    patch.pointColumnCount(),
    std::move(newPts),
    patch.materialName(),
    patch.explicitSubdivisions()};
}

namespace
{

constexpr double kClipPlaneEps = 1e-4;

BezierPatch makeClippedPatch(
  const size_t rows,
  const size_t cols,
  std::vector<BezierPatch::Point> pts,
  const BezierPatch& src)
{
  auto out = BezierPatch{
    rows, cols, std::move(pts), src.materialName(), src.explicitSubdivisions()};
  out.setMaterial(const_cast<gl::Material*>(src.material()));
  return out;
}

bool isDegenerateClippedPatch(const BezierPatch& patch)
{
  if (vm::squared_length(patch.bounds().size()) <= 1e-6)
  {
    return true;
  }
  const auto p00 = patch.evaluateAt(0.0, 0.0).xyz();
  const auto p10 = patch.evaluateAt(1.0, 0.0).xyz();
  const auto p01 = patch.evaluateAt(0.0, 1.0).xyz();
  const auto p11 = patch.evaluateAt(1.0, 1.0).xyz();
  const auto pm = patch.evaluateAt(0.5, 0.5).xyz();
  const double area = 0.5 * vm::length(vm::cross(p10 - p00, pm - p00))
                      + 0.5 * vm::length(vm::cross(p11 - p10, pm - p10))
                      + 0.5 * vm::length(vm::cross(p01 - p11, pm - p11))
                      + 0.5 * vm::length(vm::cross(p00 - p01, pm - p01));
  return area <= 1e-4;
}

std::pair<double, double> patchSignedDistanceRange(
  const BezierPatch& patch, const vm::plane3d& clipPlane)
{
  double minD = std::numeric_limits<double>::max();
  double maxD = -std::numeric_limits<double>::max();
  for (const auto& cp : patch.controlPoints())
  {
    const double d = clipPlane.point_distance(cp.xyz());
    minD = std::min(minD, d);
    maxD = std::max(maxD, d);
  }
  const size_t nV = std::max<size_t>(5u, 4u * patch.surfaceRowCount() + 1u);
  const size_t nU = std::max<size_t>(5u, 4u * patch.surfaceColumnCount() + 1u);
  for (size_t r = 0u; r < nV; ++r)
  {
    const double v = static_cast<double>(r) / static_cast<double>(nV - 1u);
    for (size_t c = 0u; c < nU; ++c)
    {
      const double u = static_cast<double>(c) / static_cast<double>(nU - 1u);
      const double d = clipPlane.point_distance(patch.evaluateAt(u, v).xyz());
      minD = std::min(minD, d);
      maxD = std::max(maxD, d);
    }
  }
  return {minD, maxD};
}

template <typename DistFn>
double bisectZeroCrossing(DistFn&& distFn, double a, double b)
{
  double da = distFn(a);
  double db = distFn(b);
  if (std::abs(da) <= 1e-9)
  {
    return a;
  }
  if (std::abs(db) <= 1e-9)
  {
    return b;
  }
  for (int iter = 0; iter < 32; ++iter)
  {
    const double mid = 0.5 * (a + b);
    const double dm = distFn(mid);
    if (std::abs(dm) <= 1e-9)
    {
      return mid;
    }
    if ((da <= 0.0 && dm <= 0.0) || (da > 0.0 && dm > 0.0))
    {
      a = mid;
      da = dm;
    }
    else
    {
      b = mid;
      db = dm;
    }
  }
  return 0.5 * (a + b);
}

BezierPatch refitGridToQuadraticPatch(
  const size_t surfRows,
  const size_t surfCols,
  const std::vector<BezierPatch::Point>& samples,
  const BezierPatch& src)
{
  const size_t rows = 2u * surfRows + 1u;
  const size_t cols = 2u * surfCols + 1u;
  auto at = [&](const size_t r, const size_t c) -> const BezierPatch::Point& {
    return samples[r * cols + c];
  };

  std::vector<BezierPatch::Point> ctrl(rows * cols);
  auto set = [&](const size_t r, const size_t c, const BezierPatch::Point& p) {
    ctrl[r * cols + c] = p;
  };

  for (size_t sr = 0u; sr < surfRows; ++sr)
  {
    const size_t r0 = 2u * sr;
    for (size_t sc = 0u; sc < surfCols; ++sc)
    {
      const size_t c0 = 2u * sc;
      const auto& p00 = at(r0, c0);
      const auto& p02 = at(r0, c0 + 2u);
      const auto& p20 = at(r0 + 2u, c0);
      const auto& p22 = at(r0 + 2u, c0 + 2u);

      const auto p01 = 2.0 * at(r0, c0 + 1u) - 0.5 * (p00 + p02);
      const auto p21 = 2.0 * at(r0 + 2u, c0 + 1u) - 0.5 * (p20 + p22);
      const auto p10 = 2.0 * at(r0 + 1u, c0) - 0.5 * (p00 + p20);
      const auto p12 = 2.0 * at(r0 + 1u, c0 + 2u) - 0.5 * (p02 + p22);
      const auto p11 = 4.0 * at(r0 + 1u, c0 + 1u) - 0.5 * (p01 + p21 + p10 + p12)
                       - 0.25 * (p00 + p02 + p20 + p22);

      set(r0, c0, p00);
      set(r0, c0 + 1u, p01);
      set(r0, c0 + 2u, p02);
      set(r0 + 1u, c0, p10);
      set(r0 + 1u, c0 + 1u, p11);
      set(r0 + 1u, c0 + 2u, p12);
      set(r0 + 2u, c0, p20);
      set(r0 + 2u, c0 + 1u, p21);
      set(r0 + 2u, c0 + 2u, p22);
    }
  }

  return makeClippedPatch(rows, cols, std::move(ctrl), src);
}

bool isPatchClosedU(const BezierPatch& patch)
{
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  for (size_t r = 0u; r < rows; ++r)
  {
    if (vm::distance(patch.controlPoint(r, 0u).xyz(), patch.controlPoint(r, cols - 1u).xyz())
        > 1e-3)
    {
      return false;
    }
  }
  return true;
}

bool isPatchClosedV(const BezierPatch& patch)
{
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  for (size_t c = 0u; c < cols; ++c)
  {
    if (vm::distance(patch.controlPoint(0u, c).xyz(), patch.controlPoint(rows - 1u, c).xyz())
        > 1e-3)
    {
      return false;
    }
  }
  return true;
}

template <typename DistFn>
std::optional<std::pair<double, double>> findSingleKeptInterval(
  DistFn&& distFn, const size_t numSteps, const bool isClosed)
{
  std::vector<std::pair<double, double>> intervals;
  bool inKept = false;
  double segStart = 0.0;

  double prevT = 0.0;
  double prevD = distFn(0.0);
  if (prevD <= kClipPlaneEps)
  {
    inKept = true;
    segStart = 0.0;
  }

  for (size_t i = 1u; i <= numSteps; ++i)
  {
    const double curT = static_cast<double>(i) / static_cast<double>(numSteps);
    const double curD = distFn(curT);
    const bool curIn = curD <= kClipPlaneEps;

    if (!inKept && curIn)
    {
      segStart = (prevD > 0.0 && curD < 0.0) ? bisectZeroCrossing(distFn, prevT, curT) : curT;
      inKept = true;
    }
    else if (inKept && !curIn)
    {
      const double segEnd =
        (prevD < 0.0 && curD > 0.0) ? bisectZeroCrossing(distFn, prevT, curT) : prevT;
      if (segEnd - segStart > 1e-5)
      {
        intervals.emplace_back(segStart, segEnd);
      }
      inKept = false;
    }

    prevT = curT;
    prevD = curD;
  }
  if (inKept && 1.0 - segStart > 1e-5)
  {
    intervals.emplace_back(segStart, 1.0);
  }

  // Merge adjacent intervals separated by numerical dust
  std::vector<std::pair<double, double>> merged;
  for (const auto& iv : intervals)
  {
    if (!merged.empty() && iv.first - merged.back().second <= 1e-4)
    {
      merged.back().second = std::max(merged.back().second, iv.second);
    }
    else
    {
      merged.push_back(iv);
    }
  }

  if (merged.size() == 1u)
  {
    return merged.front();
  }
  if (
    isClosed && merged.size() == 2u && merged[0].first <= 1e-4
    && merged[1].second >= 1.0 - 1e-4)
  {
    return std::pair<double, double>{merged[1].first, 1.0 + merged[0].second};
  }
  return std::nullopt;
}

struct StripClipCandidate
{
  BezierPatch patch;
  double maxError = 0.0;
};

std::optional<StripClipCandidate> tryClipStripAlongAxis(
  const BezierPatch& patch, const vm::plane3d& clipPlane, const bool clipAlongU)
{
  const bool closedClip = clipAlongU ? isPatchClosedU(patch) : isPatchClosedV(patch);
  const size_t keepSurfs = clipAlongU ? patch.surfaceRowCount() : patch.surfaceColumnCount();
  const size_t clipSurfs = clipAlongU ? patch.surfaceColumnCount() : patch.surfaceRowCount();
  const size_t numSteps = std::max<size_t>(32u, 8u * clipSurfs);

  auto evalWrapped = [&](const double clipParam, const double keepParam) -> BezierPatch::Point {
    const double kp = std::clamp(keepParam, 0.0, 1.0);
    double wrapCount = std::floor(clipParam);
    double frac = clipParam - wrapCount;
    if (clipParam == 1.0)
    {
      wrapCount = 0.0;
      frac = 1.0;
    }
    frac = std::clamp(frac, 0.0, 1.0);
    auto p = clipAlongU ? patch.evaluateAt(frac, kp) : patch.evaluateAt(kp, frac);
    if (wrapCount != 0.0)
    {
      const auto p0 = clipAlongU ? patch.evaluateAt(0.0, kp) : patch.evaluateAt(kp, 0.0);
      const auto p1 = clipAlongU ? patch.evaluateAt(1.0, kp) : patch.evaluateAt(kp, 1.0);
      p[3] += wrapCount * (p1[3] - p0[3]);
      p[4] += wrapCount * (p1[4] - p0[4]);
    }
    return p;
  };

  const size_t keepSamples = 2u * keepSurfs + 1u;
  std::vector<std::pair<double, double>> bounds(keepSamples);
  double spanSum = 0.0;

  for (size_t i = 0u; i < keepSamples; ++i)
  {
    const double kp = static_cast<double>(i) / static_cast<double>(keepSamples - 1u);
    auto iv = findSingleKeptInterval(
      [&](const double cp) {
        return clipPlane.point_distance(evalWrapped(cp, kp).xyz());
      },
      numSteps,
      closedClip);
    if (!iv)
    {
      return std::nullopt;
    }
    if (i > 0u && closedClip)
    {
      const auto& prev = bounds[i - 1u];
      if (std::abs((iv->first + 1.0) - prev.first) < std::abs(iv->first - prev.first))
      {
        iv->first += 1.0;
        iv->second += 1.0;
      }
      else if (std::abs((iv->first - 1.0) - prev.first) < std::abs(iv->first - prev.first))
      {
        iv->first -= 1.0;
        iv->second -= 1.0;
      }
    }
    if (
      i > 0u
      && (std::abs(iv->first - bounds[i - 1u].first) > 0.35
          || std::abs(iv->second - bounds[i - 1u].second) > 0.35))
    {
      return std::nullopt;
    }
    bounds[i] = *iv;
    spanSum += (iv->second - iv->first);
  }

  const double avgSpan = spanSum / static_cast<double>(keepSamples);
  if (avgSpan <= 1e-4)
  {
    return std::nullopt;
  }

  const size_t outClipSurfs = std::clamp<size_t>(
    static_cast<size_t>(std::lround(avgSpan * static_cast<double>(clipSurfs))),
    1u,
    clipSurfs);
  const size_t outRows = clipAlongU ? (2u * keepSurfs + 1u) : (2u * outClipSurfs + 1u);
  const size_t outCols = clipAlongU ? (2u * outClipSurfs + 1u) : (2u * keepSurfs + 1u);

  std::vector<BezierPatch::Point> samples(outRows * outCols);
  for (size_t ki = 0u; ki < keepSamples; ++ki)
  {
    const double kp = static_cast<double>(ki) / static_cast<double>(keepSamples - 1u);
    const double c0 = bounds[ki].first;
    const double c1 = bounds[ki].second;
    const size_t clipSamples = 2u * outClipSurfs + 1u;
    for (size_t ci = 0u; ci < clipSamples; ++ci)
    {
      const double frac = static_cast<double>(ci) / static_cast<double>(clipSamples - 1u);
      const double cp = c0 + (c1 - c0) * frac;
      const auto pt = evalWrapped(cp, kp);
      if (clipAlongU)
      {
        samples[ki * outCols + ci] = pt;
      }
      else
      {
        samples[ci * outCols + ki] = pt;
      }
    }
  }

  auto clipped = refitGridToQuadraticPatch(
    clipAlongU ? keepSurfs : outClipSurfs,
    clipAlongU ? outClipSurfs : keepSurfs,
    samples,
    patch);
  if (isDegenerateClippedPatch(clipped))
  {
    return std::nullopt;
  }

  // Validate clipped patch stays on kept side and cut boundary lies close to clipPlane
  double maxError = 0.0;
  const size_t checkR = std::max<size_t>(5u, 2u * clipped.surfaceRowCount() + 1u);
  const size_t checkC = std::max<size_t>(5u, 2u * clipped.surfaceColumnCount() + 1u);
  for (size_t r = 0u; r < checkR; ++r)
  {
    const double v = static_cast<double>(r) / static_cast<double>(checkR - 1u);
    for (size_t c = 0u; c < checkC; ++c)
    {
      const double u = static_cast<double>(c) / static_cast<double>(checkC - 1u);
      const double d = clipPlane.point_distance(clipped.evaluateAt(u, v).xyz());
      if (d > 0.25)
      {
        return std::nullopt;
      }
      if (d > 0.0)
      {
        maxError = std::max(maxError, d);
      }
    }
  }

  return StripClipCandidate{std::move(clipped), maxError};
}

vm::vec2d findZeroAlongParamRay(
  const BezierPatch& patch,
  const vm::plane3d& clipPlane,
  const vm::vec2d& startUv,
  const vm::vec2d& targetUv)
{
  const vm::vec2d dir = targetUv - startUv;
  // Clamp boundT so startUv + t*dir stays inside [0, 1]^2
  double boundT = 2.0;
  for (size_t axis = 0u; axis < 2u; ++axis)
  {
    if (dir[axis] > 1e-9)
    {
      boundT = std::min(boundT, (1.0 - startUv[axis]) / dir[axis]);
    }
    else if (dir[axis] < -1e-9)
    {
      boundT = std::min(boundT, (0.0 - startUv[axis]) / dir[axis]);
    }
  }
  boundT = std::max(boundT, 1.0);

  auto distAt = [&](const double t) {
    const vm::vec2d uv = vm::clamp(startUv + dir * t, vm::vec2d{0, 0}, vm::vec2d{1, 1});
    return clipPlane.point_distance(patch.evaluateAt(uv.x(), uv.y()).xyz());
  };

  constexpr int Steps = 16;
  double prevT = 0.0;
  double prevD = distAt(0.0);
  for (int i = 1; i <= Steps; ++i)
  {
    const double curT = boundT * static_cast<double>(i) / static_cast<double>(Steps);
    const double curD = distAt(curT);
    if ((prevD <= 0.0 && curD >= 0.0) || (prevD >= 0.0 && curD <= 0.0))
    {
      const double zeroT = bisectZeroCrossing(distAt, prevT, curT);
      return vm::clamp(startUv + dir * zeroT, vm::vec2d{0, 0}, vm::vec2d{1, 1});
    }
    prevT = curT;
    prevD = curD;
  }
  return vm::clamp(targetUv, vm::vec2d{0, 0}, vm::vec2d{1, 1});
}

BezierPatch buildQuadSubPatch(
  const BezierPatch& patch,
  vm::vec2d q00,
  vm::vec2d q10,
  vm::vec2d q11,
  vm::vec2d q01,
  const std::optional<vm::vec2d>& edgeMid00_01 = std::nullopt)
{
  // Verify positive (u,v) orientation Jacobian: det(q10 - q00, q01 - q00) > 0
  const vm::vec2d eU = q10 - q00;
  const vm::vec2d eV = q01 - q00;
  const double det = eU.x() * eV.y() - eU.y() * eV.x();
  bool transposed = false;
  if (det < 0.0)
  {
    std::swap(q10, q01);
    transposed = true;
  }

  auto uvAt = [&](const double s, const double t) -> vm::vec2d {
    return (1.0 - s) * (1.0 - t) * q00 + s * (1.0 - t) * q10 + s * t * q11
           + (1.0 - s) * t * q01;
  };

  std::vector<BezierPatch::Point> samples(9u);
  for (size_t r = 0u; r < 3u; ++r)
  {
    const double t = static_cast<double>(r) * 0.5;
    for (size_t c = 0u; c < 3u; ++c)
    {
      const double s = static_cast<double>(c) * 0.5;
      vm::vec2d uv = uvAt(s, t);
      if (edgeMid00_01)
      {
        if (!transposed && r == 1u && c == 0u)
        {
          uv = *edgeMid00_01;
        }
        else if (transposed && r == 0u && c == 1u)
        {
          uv = *edgeMid00_01;
        }
      }
      samples[r * 3u + c] = patch.evaluateAt(
        std::clamp(uv.x(), 0.0, 1.0), std::clamp(uv.y(), 0.0, 1.0));
    }
  }

  return refitGridToQuadraticPatch(1u, 1u, samples, patch);
}

std::optional<std::vector<BezierPatch>> tryClipDiagonalCorner(
  const BezierPatch& patch, const vm::plane3d& clipPlane)
{
  const std::array<vm::vec2d, 4u> corners{{
    {0.0, 0.0},
    {1.0, 0.0},
    {1.0, 1.0},
    {0.0, 1.0},
  }};
  std::array<bool, 4u> inside{};
  int insideCount = 0;
  for (size_t i = 0u; i < 4u; ++i)
  {
    const double d =
      clipPlane.point_distance(patch.evaluateAt(corners[i].x(), corners[i].y()).xyz());
    inside[i] = d <= kClipPlaneEps;
    if (inside[i])
    {
      ++insideCount;
    }
  }
  if (insideCount != 1 && insideCount != 3)
  {
    return std::nullopt;
  }

  struct EdgeCrossing
  {
    size_t edgeIdx = 0u;
    vm::vec2d uv;
  };
  std::vector<EdgeCrossing> crossings;
  for (size_t e = 0u; e < 4u; ++e)
  {
    const vm::vec2d a = corners[e];
    const vm::vec2d b = corners[(e + 1u) % 4u];
    auto distAt = [&](const double t) {
      const vm::vec2d uv = a + (b - a) * t;
      return clipPlane.point_distance(patch.evaluateAt(uv.x(), uv.y()).xyz());
    };
    int edgeCrossCount = 0;
    constexpr int EdgeSteps = 16;
    double prevT = 0.0;
    double prevD = distAt(0.0);
    for (int s = 1; s <= EdgeSteps; ++s)
    {
      const double curT = static_cast<double>(s) / static_cast<double>(EdgeSteps);
      const double curD = distAt(curT);
      if ((prevD <= 0.0 && curD > 0.0) || (prevD > 0.0 && curD <= 0.0))
      {
        const double zt = bisectZeroCrossing(distAt, prevT, curT);
        crossings.push_back(EdgeCrossing{e, a + (b - a) * zt});
        ++edgeCrossCount;
      }
      prevT = curT;
      prevD = curD;
    }
    if (edgeCrossCount > 1)
    {
      return std::nullopt;
    }
  }
  if (crossings.size() != 2u)
  {
    return std::nullopt;
  }

  auto findCrossingOnEdge = [&](const size_t e) -> std::optional<vm::vec2d> {
    for (const auto& cr : crossings)
    {
      if (cr.edgeIdx == e)
      {
        return cr.uv;
      }
    }
    return std::nullopt;
  };

  std::vector<BezierPatch> out;
  if (insideCount == 1)
  {
    size_t k = 0u;
    for (size_t i = 0u; i < 4u; ++i)
    {
      if (inside[i])
      {
        k = i;
        break;
      }
    }
    const auto eNext = findCrossingOnEdge(k);
    const auto ePrev = findCrossingOnEdge((k + 3u) % 4u);
    if (!eNext || !ePrev)
    {
      return std::nullopt;
    }
    const vm::vec2d ck = corners[k];
    vm::vec2d ea = *ePrev;
    vm::vec2d eb = *eNext;
    const vm::vec2d midGuess = 0.5 * (ea + eb);
    const vm::vec2d eMid = findZeroAlongParamRay(patch, clipPlane, ck, midGuess);

    const vm::vec2d dS = eb - ea;
    const vm::vec2d dT = midGuess - ck;
    if (dS.x() * dT.y() - dS.y() * dT.x() < 0.0)
    {
      std::swap(ea, eb);
    }

    std::vector<BezierPatch::Point> samples(9u);
    const auto pApex = patch.evaluateAt(ck.x(), ck.y());
    samples[0] = pApex;
    samples[1] = pApex;
    samples[2] = pApex;
    const vm::vec2d m0 = 0.5 * (ck + ea);
    const vm::vec2d m1 = 0.5 * (ck + eMid);
    const vm::vec2d m2 = 0.5 * (ck + eb);
    samples[3] = patch.evaluateAt(m0.x(), m0.y());
    samples[4] = patch.evaluateAt(m1.x(), m1.y());
    samples[5] = patch.evaluateAt(m2.x(), m2.y());
    samples[6] = patch.evaluateAt(ea.x(), ea.y());
    samples[7] = patch.evaluateAt(eMid.x(), eMid.y());
    samples[8] = patch.evaluateAt(eb.x(), eb.y());

    auto tri = refitGridToQuadraticPatch(1u, 1u, samples, patch);
    if (!isDegenerateClippedPatch(tri))
    {
      out.push_back(std::move(tri));
    }
    return out;
  }

  // insideCount == 3: one corner c is clipped away
  size_t c = 0u;
  for (size_t i = 0u; i < 4u; ++i)
  {
    if (!inside[i])
    {
      c = i;
      break;
    }
  }
  const auto eA = findCrossingOnEdge(c);
  const auto eB = findCrossingOnEdge((c + 3u) % 4u);
  if (!eA || !eB)
  {
    return std::nullopt;
  }
  const vm::vec2d c1 = corners[(c + 1u) % 4u];
  const vm::vec2d c2 = corners[(c + 2u) % 4u]; // opposite clipped corner
  const vm::vec2d c3 = corners[(c + 3u) % 4u];

  const vm::vec2d eMid = findZeroAlongParamRay(patch, clipPlane, c2, 0.5 * (*eA + *eB));
  const vm::vec2d eMid1 = findZeroAlongParamRay(patch, clipPlane, c2, 0.5 * (*eA + eMid));
  const vm::vec2d eMid2 = findZeroAlongParamRay(patch, clipPlane, c2, 0.5 * (eMid + *eB));

  auto q1 = buildQuadSubPatch(patch, *eA, c1, c2, eMid, eMid1);
  auto q2 = buildQuadSubPatch(patch, eMid, c2, c3, *eB, eMid2);
  if (!isDegenerateClippedPatch(q1))
  {
    out.push_back(std::move(q1));
  }
  if (!isDegenerateClippedPatch(q2))
  {
    out.push_back(std::move(q2));
  }
  return out;
}

BezierPatch extractSingleSurface3x3(
  const BezierPatch& patch, const size_t sr, const size_t sc)
{
  std::vector<BezierPatch::Point> pts(9u);
  for (size_t r = 0u; r < 3u; ++r)
  {
    for (size_t c = 0u; c < 3u; ++c)
    {
      pts[r * 3u + c] = patch.controlPoint(2u * sr + r, 2u * sc + c);
    }
  }
  return makeClippedPatch(3u, 3u, std::move(pts), patch);
}

std::array<BezierPatch, 4u> subdivideSingleSurface2x2(const BezierPatch& patch)
{
  // Exact quadratic de Casteljau 2x2 subdivision of a 3x3 Bezier patch
  auto splitCurve = [](
                      const BezierPatch::Point& a,
                      const BezierPatch::Point& b,
                      const BezierPatch::Point& c)
    -> std::array<BezierPatch::Point, 5u> {
    const auto ab = 0.5 * (a + b);
    const auto bc = 0.5 * (b + c);
    const auto mid = 0.5 * (ab + bc);
    return {a, ab, mid, bc, c};
  };

  std::array<std::array<BezierPatch::Point, 5u>, 3u> rowSplit{};
  for (size_t r = 0u; r < 3u; ++r)
  {
    rowSplit[r] = splitCurve(
      patch.controlPoint(r, 0u), patch.controlPoint(r, 1u), patch.controlPoint(r, 2u));
  }

  std::array<std::array<BezierPatch::Point, 5u>, 5u> grid{};
  for (size_t c = 0u; c < 5u; ++c)
  {
    const auto col = splitCurve(rowSplit[0][c], rowSplit[1][c], rowSplit[2][c]);
    for (size_t r = 0u; r < 5u; ++r)
    {
      grid[r][c] = col[r];
    }
  }

  auto makeQuad = [&](const size_t r0, const size_t c0) {
    std::vector<BezierPatch::Point> pts(9u);
    for (size_t r = 0u; r < 3u; ++r)
    {
      for (size_t c = 0u; c < 3u; ++c)
      {
        pts[r * 3u + c] = grid[r0 + r][c0 + c];
      }
    }
    return makeClippedPatch(3u, 3u, std::move(pts), patch);
  };

  return {makeQuad(0u, 0u), makeQuad(0u, 2u), makeQuad(2u, 0u), makeQuad(2u, 2u)};
}

std::vector<BezierPatch> clipPatchRecursive(
  const BezierPatch& patch, const vm::plane3d& clipPlane, const int depth)
{
  const auto [minD, maxD] = patchSignedDistanceRange(patch, clipPlane);
  if (maxD <= kClipPlaneEps)
  {
    auto copy = patch;
    copy.setMaterial(const_cast<gl::Material*>(patch.material()));
    return {std::move(copy)};
  }
  if (minD >= -kClipPlaneEps)
  {
    return {};
  }

  // Case A & B: clean strip along U or V (including closed-seam cylinder wrap)
  auto stripU = tryClipStripAlongAxis(patch, clipPlane, true);
  auto stripV = tryClipStripAlongAxis(patch, clipPlane, false);
  if (stripU && stripV)
  {
    return {stripU->maxError <= stripV->maxError ? std::move(stripU->patch)
                                                 : std::move(stripV->patch)};
  }
  if (stripU)
  {
    return {std::move(stripU->patch)};
  }
  if (stripV)
  {
    return {std::move(stripV->patch)};
  }

  // Case C: single-surface diagonal corner cut (1 corner or 3 corners kept)
  if (patch.surfaceRowCount() == 1u && patch.surfaceColumnCount() == 1u)
  {
    if (auto diag = tryClipDiagonalCorner(patch, clipPlane))
    {
      return std::move(*diag);
    }
  }

  // Case D: decompose multi-surface patches into 3x3 subsurfaces and clip each
  if (patch.surfaceRowCount() > 1u || patch.surfaceColumnCount() > 1u)
  {
    std::vector<BezierPatch> result;
    for (size_t sr = 0u; sr < patch.surfaceRowCount(); ++sr)
    {
      for (size_t sc = 0u; sc < patch.surfaceColumnCount(); ++sc)
      {
        auto sub = extractSingleSurface3x3(patch, sr, sc);
        auto subClipped = clipPatchRecursive(sub, clipPlane, depth);
        for (auto& piece : subClipped)
        {
          result.push_back(std::move(piece));
        }
      }
    }
    return result;
  }

  // Fallback for curved dome/S-curve intersections on a single 3x3 patch
  if (depth < 2)
  {
    std::vector<BezierPatch> result;
    for (auto& quad : subdivideSingleSurface2x2(patch))
    {
      auto subClipped = clipPatchRecursive(quad, clipPlane, depth + 1);
      for (auto& piece : subClipped)
      {
        result.push_back(std::move(piece));
      }
    }
    return result;
  }

  // Depth limit reached: keep sub-patch if center lies on kept half-space
  if (clipPlane.point_distance(patch.evaluateAt(0.5, 0.5).xyz()) <= kClipPlaneEps)
  {
    auto copy = patch;
    copy.setMaterial(const_cast<gl::Material*>(patch.material()));
    return {std::move(copy)};
  }
  return {};
}

} // namespace

std::vector<BezierPatch> clipPatchByPlane(
  const BezierPatch& patch, const vm::plane3d& clipPlane)
{
  return clipPatchRecursive(patch, clipPlane, 0);
}

namespace
{

constexpr double kMergeEdgeMatchEps = 0.25;
constexpr double kMergeUvTileMatchEps = 0.15;
constexpr double kMergeUvAverageMaxDist = 0.25;
constexpr size_t kMergeMaxDim = 63u;
constexpr size_t kMergeMaxPoints = 2048u;
constexpr size_t kMergeMaxResampleDim = 31u;

BezierPatch rotatePatchGridCW(const BezierPatch& patch, const size_t turnsCW)
{
  const size_t turns = turnsCW % 4u;
  if (turns == 0u)
  {
    auto copy = patch;
    copy.setMaterial(const_cast<gl::Material*>(patch.material()));
    return copy;
  }

  const size_t srcR = patch.pointRowCount();
  const size_t srcC = patch.pointColumnCount();
  const size_t dstR = (turns % 2u == 1u) ? srcC : srcR;
  const size_t dstC = (turns % 2u == 1u) ? srcR : srcC;

  auto points = std::vector<BezierPatch::Point>(dstR * dstC);
  for (size_t r = 0u; r < dstR; ++r)
  {
    for (size_t c = 0u; c < dstC; ++c)
    {
      size_t sr = 0u;
      size_t sc = 0u;
      switch (turns)
      {
      case 1u:
        sr = srcR - 1u - c;
        sc = r;
        break;
      case 2u:
        sr = srcR - 1u - r;
        sc = srcC - 1u - c;
        break;
      case 3u:
        sr = c;
        sc = srcC - 1u - r;
        break;
      default:
        sr = r;
        sc = c;
        break;
      }
      points[r * dstC + c] = patch.controlPoint(sr, sc);
    }
  }

  auto sub = patch.explicitSubdivisions();
  if (sub && turns % 2u == 1u)
  {
    sub = PatchSubdivisions{sub->vertical, sub->horizontal};
  }
  auto result = BezierPatch{dstR, dstC, std::move(points), patch.materialName(), sub};
  result.setMaterial(const_cast<gl::Material*>(patch.material()));
  return result;
}

BezierPatch flipPatchRows(const BezierPatch& patch)
{
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  auto points = std::vector<BezierPatch::Point>(rows * cols);
  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      points[r * cols + c] = patch.controlPoint(rows - 1u - r, c);
    }
  }
  auto result = BezierPatch{
    rows, cols, std::move(points), patch.materialName(), patch.explicitSubdivisions()};
  result.setMaterial(const_cast<gl::Material*>(patch.material()));
  return result;
}

bool edgeColumnIsNonDegenerate(const BezierPatch& patch, const size_t col)
{
  const size_t rows = patch.pointRowCount();
  const auto p0 = patch.controlPoint(0u, col).xyz();
  for (size_t r = 1u; r < rows; ++r)
  {
    if (vm::distance(p0, patch.controlPoint(r, col).xyz()) > kMergeEdgeMatchEps)
    {
      return true;
    }
  }
  return false;
}

vm::vec3d averageColumnEdgeNormal(const BezierPatch& patch, const bool rightEdge)
{
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  const size_t c = rightEdge ? (cols - 2u) : 0u;

  auto sum = vm::vec3d::zero();
  for (size_t r = 0u; r + 1u < rows; ++r)
  {
    const auto p00 = patch.controlPoint(r, c).xyz();
    const auto p01 = patch.controlPoint(r, c + 1u).xyz();
    const auto p10 = patch.controlPoint(r + 1u, c).xyz();
    const auto p11 = patch.controlPoint(r + 1u, c + 1u).xyz();

    auto n = vm::cross(p10 - p00, p01 - p00);
    if (vm::squared_length(n) <= 1e-12)
    {
      n = vm::cross(p01 - p11, p10 - p11);
    }
    const double len = vm::length(n);
    if (len > 1e-6)
    {
      sum = sum + (n / len);
    }
  }
  const double sumLen = vm::length(sum);
  return sumLen > 1e-6 ? (sum / sumLen) : vm::vec3d::zero();
}

BezierPatch stitchRightToLeft(const BezierPatch& a, const BezierPatch& b)
{
  const size_t rows = a.pointRowCount();
  const size_t colsA = a.pointColumnCount();
  const size_t colsB = b.pointColumnCount();
  const size_t outCols = colsA + colsB - 1u;

  const auto uvA0 = vm::vec2d{
    a.controlPoint(0u, colsA - 1u)[3], a.controlPoint(0u, colsA - 1u)[4]};
  const auto uvB0 = vm::vec2d{b.controlPoint(0u, 0u)[3], b.controlPoint(0u, 0u)[4]};
  const auto diff0 = uvB0 - uvA0;
  const auto intShift = vm::vec2d{std::round(diff0.x()), std::round(diff0.y())};

  bool shiftApplies = true;
  for (size_t r = 0u; r < rows; ++r)
  {
    const auto uvA = vm::vec2d{
      a.controlPoint(r, colsA - 1u)[3], a.controlPoint(r, colsA - 1u)[4]};
    const auto uvB = vm::vec2d{b.controlPoint(r, 0u)[3], b.controlPoint(r, 0u)[4]};
    if (vm::length((uvB - intShift) - uvA) > kMergeUvTileMatchEps)
    {
      shiftApplies = false;
      break;
    }
  }
  const auto uvShift = shiftApplies ? intShift : vm::vec2d{0.0, 0.0};

  auto points = std::vector<BezierPatch::Point>(rows * outCols);
  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c + 1u < colsA; ++c)
    {
      points[r * outCols + c] = a.controlPoint(r, c);
    }

    const auto& ptA = a.controlPoint(r, colsA - 1u);
    const auto& ptB = b.controlPoint(r, 0u);
    const auto pos = 0.5 * (ptA.xyz() + ptB.xyz());
    const auto uvA = vm::vec2d{ptA[3], ptA[4]};
    const auto uvBShifted = vm::vec2d{ptB[3], ptB[4]} - uvShift;
    const auto uv =
      (vm::length(uvBShifted - uvA) <= kMergeUvAverageMaxDist) ? (0.5 * (uvA + uvBShifted))
                                                               : uvA;
    points[r * outCols + (colsA - 1u)] =
      BezierPatch::Point{pos.x(), pos.y(), pos.z(), uv.x(), uv.y()};

    for (size_t c = 1u; c < colsB; ++c)
    {
      auto pt = b.controlPoint(r, c);
      pt[3] -= uvShift.x();
      pt[4] -= uvShift.y();
      points[r * outCols + (colsA - 1u + c)] = pt;
    }
  }

  auto combinedSub = std::optional<PatchSubdivisions>{};
  if (a.explicitSubdivisions() && b.explicitSubdivisions())
  {
    combinedSub = PatchSubdivisions{
      std::max(a.explicitSubdivisions()->horizontal, b.explicitSubdivisions()->horizontal),
      a.explicitSubdivisions()->vertical + b.explicitSubdivisions()->vertical};
  }
  auto result =
    BezierPatch{rows, outCols, std::move(points), a.materialName(), combinedSub};
  result.setMaterial(const_cast<gl::Material*>(a.material()));
  return result;
}

struct MatchedPair
{
  BezierPatch merged;
  bool exactRowCount = false;
  double normalAlignmentDot = 0.0;
};

std::optional<MatchedPair> tryMatchRightToLeft(const BezierPatch& a, const BezierPatch& b)
{
  const size_t rowsA = a.pointRowCount();
  const size_t colsA = a.pointColumnCount();
  const size_t rowsB = b.pointRowCount();
  const size_t colsB = b.pointColumnCount();

  const size_t outCols = colsA + colsB - 1u;
  if (outCols > kMergeMaxDim)
  {
    return std::nullopt;
  }

  // Quick endpoint check before full edge scan
  if (
    vm::distance(a.controlPoint(0u, colsA - 1u).xyz(), b.controlPoint(0u, 0u).xyz())
      > kMergeEdgeMatchEps
    || vm::distance(
         a.controlPoint(rowsA - 1u, colsA - 1u).xyz(),
         b.controlPoint(rowsB - 1u, 0u).xyz())
         > kMergeEdgeMatchEps)
  {
    return std::nullopt;
  }

  if (!edgeColumnIsNonDegenerate(a, colsA - 1u) || !edgeColumnIsNonDegenerate(b, 0u))
  {
    return std::nullopt;
  }

  if (rowsA == rowsB)
  {
    if (rowsA > kMergeMaxDim || rowsA * outCols > kMergeMaxPoints)
    {
      return std::nullopt;
    }
    for (size_t r = 0u; r < rowsA; ++r)
    {
      if (
        vm::distance(a.controlPoint(r, colsA - 1u).xyz(), b.controlPoint(r, 0u).xyz())
        > kMergeEdgeMatchEps)
      {
        return std::nullopt;
      }
    }

    const auto nA = averageColumnEdgeNormal(a, true);
    const auto nB = averageColumnEdgeNormal(b, false);
    const double alignDot =
      (vm::squared_length(nA) > 1e-6 && vm::squared_length(nB) > 1e-6) ? vm::dot(nA, nB)
                                                                       : 0.0;
    return MatchedPair{stitchRightToLeft(a, b), true, alignDot};
  }

  // Different control-point counts: verify both boundary curves coincide geometrically
  for (size_t k = 1u; k < 8u; ++k)
  {
    const double t = static_cast<double>(k) / 8.0;
    if (
      vm::distance(a.evaluateAt(1.0, t).xyz(), b.evaluateAt(0.0, t).xyz())
      > kMergeEdgeMatchEps)
    {
      return std::nullopt;
    }
  }

  const size_t lcmSurf = std::lcm(a.surfaceRowCount(), b.surfaceRowCount());
  const size_t targetRows =
    (2u * lcmSurf + 1u <= kMergeMaxResampleDim) ? (2u * lcmSurf + 1u)
                                                : std::max(rowsA, rowsB);
  if (targetRows > kMergeMaxDim || targetRows * outCols > kMergeMaxPoints)
  {
    return std::nullopt;
  }

  auto resampledA = (rowsA == targetRows) ? a : resamplePatch(a, targetRows, colsA);
  resampledA.setMaterial(const_cast<gl::Material*>(a.material()));
  auto resampledB = (rowsB == targetRows) ? b : resamplePatch(b, targetRows, colsB);
  resampledB.setMaterial(const_cast<gl::Material*>(b.material()));

  for (size_t r = 0u; r < targetRows; ++r)
  {
    if (
      vm::distance(
        resampledA.controlPoint(r, colsA - 1u).xyz(), resampledB.controlPoint(r, 0u).xyz())
      > kMergeEdgeMatchEps)
    {
      return std::nullopt;
    }
  }

  const auto nA = averageColumnEdgeNormal(resampledA, true);
  const auto nB = averageColumnEdgeNormal(resampledB, false);
  const double alignDot =
    (vm::squared_length(nA) > 1e-6 && vm::squared_length(nB) > 1e-6) ? vm::dot(nA, nB)
                                                                     : 0.0;
  return MatchedPair{stitchRightToLeft(resampledA, resampledB), false, alignDot};
}

} // namespace

std::vector<PatchMergeResult> mergePatches(const std::vector<const BezierPatch*>& patches)
{
  auto clusters = std::vector<PatchMergeResult>{};
  clusters.reserve(patches.size());
  for (size_t i = 0u; i < patches.size(); ++i)
  {
    if (!patches[i])
    {
      continue;
    }
    auto copy = *patches[i];
    copy.setMaterial(const_cast<gl::Material*>(patches[i]->material()));
    clusters.push_back(PatchMergeResult{std::move(copy), {i}});
  }

  struct ClusterCache
  {
    std::array<BezierPatch, 4> rotated;
    std::array<BezierPatch, 4> rotatedFlipped;
    vm::bbox3d paddedBounds;
  };

  const auto buildCache = [](const BezierPatch& patch) {
    auto rot = std::array<BezierPatch, 4>{
      rotatePatchGridCW(patch, 0u),
      rotatePatchGridCW(patch, 1u),
      rotatePatchGridCW(patch, 2u),
      rotatePatchGridCW(patch, 3u),
    };
    auto rotFlip = std::array<BezierPatch, 4>{
      flipPatchRows(rot[0]),
      flipPatchRows(rot[1]),
      flipPatchRows(rot[2]),
      flipPatchRows(rot[3]),
    };
    return ClusterCache{
      std::move(rot), std::move(rotFlip), patch.bounds().expand(kMergeEdgeMatchEps)};
  };

  auto caches = std::vector<ClusterCache>{};
  caches.reserve(clusters.size());
  for (const auto& cluster : clusters)
  {
    caches.push_back(buildCache(cluster.patch));
  }

  struct BestMerge
  {
    size_t idxA = 0u;
    size_t idxB = 0u;
    std::tuple<bool, bool, bool, double> score{false, false, false, -2.0};
    BezierPatch merged;
  };

  while (clusters.size() >= 2u)
  {
    auto best = std::optional<BestMerge>{};
    for (size_t i = 0u; i < clusters.size(); ++i)
    {
      for (size_t j = i + 1u; j < clusters.size(); ++j)
      {
        if (!caches[i].paddedBounds.intersects(caches[j].paddedBounds))
        {
          continue;
        }
        const bool sameMaterial =
          clusters[i].patch.materialName() == clusters[j].patch.materialName();

        for (const bool flipB : {false, true})
        {
          const auto upperBound = std::tuple{sameMaterial, !flipB, true, 1.1};
          if (best && upperBound <= best->score)
          {
            continue;
          }
          for (size_t turnsA = 0u; turnsA < 4u; ++turnsA)
          {
            for (size_t turnsB = 0u; turnsB < 4u; ++turnsB)
            {
              const auto& candA = caches[i].rotated[turnsA];
              const auto& candB =
                flipB ? caches[j].rotatedFlipped[turnsB] : caches[j].rotated[turnsB];
              if (auto matched = tryMatchRightToLeft(candA, candB))
              {
                const auto score = std::tuple{
                  sameMaterial,
                  !flipB,
                  matched->exactRowCount,
                  matched->normalAlignmentDot};
                if (!best || score > best->score)
                {
                  best = BestMerge{i, j, score, std::move(matched->merged)};
                }
              }
            }
          }
        }
      }
    }

    if (!best)
    {
      break;
    }

    clusters[best->idxA].patch = std::move(best->merged);
    auto& dstSources = clusters[best->idxA].sourceIndices;
    const auto& srcSources = clusters[best->idxB].sourceIndices;
    dstSources.insert(dstSources.end(), srcSources.begin(), srcSources.end());
    caches[best->idxA] = buildCache(clusters[best->idxA].patch);

    clusters.erase(clusters.begin() + static_cast<std::ptrdiff_t>(best->idxB));
    caches.erase(caches.begin() + static_cast<std::ptrdiff_t>(best->idxB));
  }

  return clusters;
}

} // namespace tb::mdl

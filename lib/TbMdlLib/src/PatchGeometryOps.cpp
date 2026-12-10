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
#include <optional>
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
  const auto& grid = patchNode.grid();
  const size_t gRows = grid.pointRowCount;
  const size_t gCols = grid.pointColumnCount;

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
        info.polyline.push_back(grid.point(rIdx, c).position);
      }
    }
    else
    {
      const size_t cIdx = (side == PatchEdgeSide::Left) ? 0u : (gCols - 1u);
      info.polyline.reserve(gRows);
      for (size_t r = 0u; r < gRows; ++r)
      {
        info.polyline.push_back(grid.point(r, cIdx).position);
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

  std::vector<BezierPatch::Point> newPts = working.controlPoints();
  bool anyMoved = false;
  for (auto& pt : newPts)
  {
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
        anyMoved = true;
      }
    }
  }

  if (!anyMoved)
  {
    return Error{"Inset volume does not intersect patch"};
  }

  return BezierPatch{
    working.pointRowCount(),
    working.pointColumnCount(),
    std::move(newPts),
    working.materialName(),
    working.explicitSubdivisions()};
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

} // namespace tb::mdl

/*
 Copyright (C) 2026 TrenchBroom contributors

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

#include "ui/CurveShapeGeometry.h"

#include "mdl/BrushBuilder.h"
#include "mdl/Grid.h"

#include "kd/result.h"

#include "vm/constants.h"
#include "vm/scalar.h"
#include "vm/util.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tb::ui
{
namespace
{

constexpr double EpsPoint = 1e-3;
constexpr double EpsZero = 1e-6;
constexpr double EpsVertexMatch = 1e-5;
constexpr double MinPolygonArea = 0.25;
constexpr double MinPolygonAltitude = 0.25;
constexpr double SharpAngleCutoff = 2.0 * vm::Cd::pi() / 3.0; // 120 degrees

double cross2D(const vm::vec2d& a, const vm::vec2d& b)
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
  for (size_t i = 0u; i < poly.size(); ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1u) % poly.size()];
    sum += cross2D(a, b);
  }
  return 0.5 * sum;
}

vm::vec2d snap2D(
  const vm::vec2d& point2d, const CurvePlaneFrame& frame, const double snapStep)
{
  if (snapStep <= 0.0)
  {
    return point2d;
  }

  const auto p3 = frame.to3D(point2d, 0.0);
  auto snapped3 = vm::vec3d{};
  switch (vm::find_abs_max_component(frame.plane.normal))
  {
  case vm::axis::x:
    snapped3[1] = vm::snap(p3.y(), snapStep);
    snapped3[2] = vm::snap(p3.z(), snapStep);
    snapped3[0] = frame.plane.xAt(snapped3.yz());
    break;
  case vm::axis::y:
    snapped3[0] = vm::snap(p3.x(), snapStep);
    snapped3[2] = vm::snap(p3.z(), snapStep);
    snapped3[1] = frame.plane.yAt(snapped3.xz());
    break;
  case vm::axis::z:
    snapped3[0] = vm::snap(p3.x(), snapStep);
    snapped3[1] = vm::snap(p3.y(), snapStep);
    snapped3[2] = frame.plane.zAt(snapped3.xy());
    break;
  }
  return frame.to2D(snapped3);
}

void deduplicateCyclic(std::vector<vm::vec2d>& poly, const double eps)
{
  const double epsSq = eps * eps;
  auto dedup = std::vector<vm::vec2d>{};
  dedup.reserve(poly.size());
  for (const auto& p : poly)
  {
    if (dedup.empty() || vm::squared_distance(dedup.back(), p) >= epsSq)
    {
      dedup.push_back(p);
    }
  }
  while (dedup.size() >= 2u && vm::squared_distance(dedup.back(), dedup.front()) < epsSq)
  {
    dedup.pop_back();
  }
  poly = std::move(dedup);
}

std::optional<std::vector<vm::vec2d>> finalizePolygon2D(std::vector<vm::vec2d> poly)
{
  for (const auto& p : poly)
  {
    if (!vm::is_finite(p))
    {
      return std::nullopt;
    }
  }

  deduplicateCyclic(poly, EpsVertexMatch);
  if (poly.size() < 3u)
  {
    return std::nullopt;
  }

  if (signedArea2D(poly) < 0.0)
  {
    std::reverse(poly.begin(), poly.end());
  }

  // Remove collinear or reflex vertices (e.g. from coarse-grid snapping on sharp hairpins)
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
      if (cross2D(curr - prev, next - curr) <= EpsZero)
      {
        poly.erase(poly.begin() + static_cast<std::ptrdiff_t>(i));
        changed = true;
        break;
      }
    }
  }

  deduplicateCyclic(poly, EpsVertexMatch);
  if (!isConvexCcwPolygon(poly))
  {
    return std::nullopt;
  }

  return poly;
}

std::vector<vm::vec2d> clipPolygonHalfPlane(
  const std::vector<vm::vec2d>& poly,
  const vm::vec2d& planeOrigin,
  const vm::vec2d& planeNormal,
  const bool keepNonNegative)
{
  if (poly.empty())
  {
    return {};
  }

  const double sign = keepNonNegative ? 1.0 : -1.0;
  const auto signedDist = [&](const vm::vec2d& p) {
    return sign * vm::dot(p - planeOrigin, planeNormal);
  };

  auto out = std::vector<vm::vec2d>{};
  out.reserve(poly.size() + 2u);

  const size_t n = poly.size();
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1u) % n];
    const double da = signedDist(a);
    const double db = signedDist(b);
    const bool inA = da >= -1e-9;
    const bool inB = db >= -1e-9;

    if (inA && inB)
    {
      out.push_back(b);
    }
    else if (inA && !inB)
    {
      const double denom = da - db;
      if (std::abs(denom) > 1e-12)
      {
        out.push_back(a + (da / denom) * (b - a));
      }
    }
    else if (!inA && inB)
    {
      const double denom = da - db;
      if (std::abs(denom) > 1e-12)
      {
        out.push_back(a + (da / denom) * (b - a));
      }
      out.push_back(b);
    }
  }

  return out;
}

struct SegmentInfo
{
  vm::vec2d a;
  vm::vec2d b;
  double length = 0.0;
  vm::vec2d t;
  vm::vec2d l;
  double uStart = 0.0;
  double uEnd = 0.0;
};

struct VertexPair
{
  vm::vec2d raw;
  vm::vec2d snapped;
};

struct CornerInfo
{
  bool active = false;
  bool mergedMitre = false;
  bool clamped = false;
  size_t inSeg = 0u;
  size_t outSeg = 0u;
  vm::vec2d p;
  double theta = 0.0;
  double s = 1.0;
  vm::vec2d nIn0;
  vm::vec2d nOut0;
  vm::vec2d nIn1;
  vm::vec2d nOut1;
  vm::vec2d bOut;
  vm::vec2d bSep;
  double uRaw = 0.0;
  double uTarget = 0.0;
  double u = 0.0;
  double rho = 0.0;
  double R = 0.0;

  vm::vec2d I_raw;
  vm::vec2d I_s;
  vm::vec2d O0_raw;
  vm::vec2d O0_s;
  vm::vec2d O1_raw;
  vm::vec2d O1_s;
  bool hasMitre = false;
  vm::vec2d M_raw;
  vm::vec2d M_s;
  bool hasInnerMitre = false;
  vm::vec2d I_inner_raw;
  vm::vec2d I_inner_s;
};

void appendSharedVertices(const CornerInfo& corner, std::vector<VertexPair>& pairs)
{
  if (!corner.active)
  {
    return;
  }
  pairs.push_back(VertexPair{corner.I_raw, corner.I_s});
  pairs.push_back(VertexPair{corner.O0_raw, corner.O0_s});
  pairs.push_back(VertexPair{corner.O1_raw, corner.O1_s});
  if (corner.hasMitre)
  {
    pairs.push_back(VertexPair{corner.M_raw, corner.M_s});
  }
  if (corner.hasInnerMitre)
  {
    pairs.push_back(VertexPair{corner.I_inner_raw, corner.I_inner_s});
  }
}

vm::vec2d snapSharedOrGrid(
  const vm::vec2d& rawPoint,
  const std::vector<VertexPair>& sharedVertices,
  const CurvePlaneFrame& frame,
  const double snapStep)
{
  if (snapStep <= 0.0)
  {
    return rawPoint;
  }

  const double matchSq = EpsVertexMatch * EpsVertexMatch;
  for (const auto& pair : sharedVertices)
  {
    if (vm::squared_distance(rawPoint, pair.raw) <= matchSq)
    {
      return pair.snapped;
    }
  }
  return snap2D(rawPoint, frame, snapStep);
}

void emitPolygon(
  std::vector<vm::vec2d> poly, const CurvePlaneFrame& frame, CurveBandGeometry& result)
{
  if (auto finalized = finalizePolygon2D(std::move(poly)))
  {
    auto poly3D = std::vector<vm::vec3d>{};
    poly3D.reserve(finalized->size());
    for (const auto& p2 : *finalized)
    {
      poly3D.push_back(frame.to3D(p2, 0.0));
    }
    result.polygons2D.push_back(std::move(*finalized));
    result.polygons3D.push_back(std::move(poly3D));
  }
}

} // namespace

vm::vec2d CurvePlaneFrame::to2D(const vm::vec3d& point3d) const
{
  const auto delta = point3d - origin;
  return vm::vec2d{vm::dot(delta, uAxis), vm::dot(delta, vAxis)};
}

vm::vec3d CurvePlaneFrame::to3D(const vm::vec2d& point2d, const double height) const
{
  return origin + point2d.x() * uAxis + point2d.y() * vAxis + height * normal;
}

CurvePlaneFrame makeCurvePlaneFrame(const vm::plane3d& plane, const vm::vec3d& origin)
{
  const auto normalLen = vm::length(plane.normal);
  const auto n =
    normalLen > EpsZero ? (plane.normal / normalLen) : vm::vec3d{0.0, 0.0, 1.0};
  const auto majorAxis = vm::find_abs_max_component(n);
  const auto u0 =
    (majorAxis == vm::axis::x) ? vm::vec3d{0.0, 1.0, 0.0} : vm::vec3d{1.0, 0.0, 0.0};
  const auto u = vm::normalize(u0 - vm::dot(u0, n) * n);
  const auto v = vm::normalize(vm::cross(n, u));
  return CurvePlaneFrame{plane, origin, u, v, n};
}

double effectiveCurveSnapGrid(const mdl::Grid& grid, const double width)
{
  if (!grid.snap())
  {
    return 0.0;
  }

  const double g = grid.actualSize();
  if (g < 4.0)
  {
    return 0.0;
  }

  if (width >= 2.0 * g)
  {
    return g;
  }

  if (width < 2.0)
  {
    return 0.0;
  }

  double step = g;
  while (step > 1.0 && step > width * 0.5)
  {
    step *= 0.5;
  }
  return std::max(1.0, step);
}

bool isConvexCcwPolygon(const std::vector<vm::vec2d>& polygon)
{
  const size_t n = polygon.size();
  if (n < 3u)
  {
    return false;
  }

  for (const auto& p : polygon)
  {
    if (!vm::is_finite(p))
    {
      return false;
    }
  }

  const double area = signedArea2D(polygon);
  if (area < MinPolygonArea)
  {
    return false;
  }

  double maxEdge = 0.0;
  double totalTurn = 0.0;
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& prev = polygon[(i + n - 1u) % n];
    const auto& curr = polygon[i];
    const auto& next = polygon[(i + 1u) % n];

    const auto ePrev = curr - prev;
    const auto eNext = next - curr;
    const double lenNext = vm::length(eNext);
    if (vm::length(ePrev) <= EpsVertexMatch || lenNext <= EpsVertexMatch)
    {
      return false;
    }
    maxEdge = std::max(maxEdge, lenNext);

    const double c = cross2D(ePrev, eNext);
    if (c <= EpsZero)
    {
      return false;
    }

    totalTurn += std::atan2(c, vm::dot(ePrev, eNext));
  }

  if (maxEdge <= EpsZero || (2.0 * area / maxEdge) < MinPolygonAltitude)
  {
    return false;
  }

  return std::abs(totalTurn - vm::Cd::two_pi()) < 1e-2;
}

CurveBandGeometry buildCurveBandGeometry(
  const std::vector<vm::vec3d>& points,
  const bool closed,
  const vm::plane3d& plane,
  const CurveShapeParameters& params,
  const mdl::Grid& grid)
{
  auto result = CurveBandGeometry{};
  if (points.empty() || params.width <= 0.0)
  {
    return result;
  }

  result.frame = makeCurvePlaneFrame(plane, points.front());
  const auto& frame = result.frame;

  // Step 1: Project to 2D and remove near-duplicate consecutive vertices
  auto clean = std::vector<vm::vec2d>{};
  clean.reserve(points.size());
  const double epsPtSq = EpsPoint * EpsPoint;
  for (const auto& p3 : points)
  {
    const auto p2 = frame.to2D(p3);
    if (!vm::is_finite(p2))
    {
      continue;
    }
    if (clean.empty() || vm::squared_distance(clean.back(), p2) >= epsPtSq)
    {
      clean.push_back(p2);
    }
  }
  if (closed)
  {
    while (clean.size() >= 2u && vm::squared_distance(clean.back(), clean.front()) < epsPtSq)
    {
      clean.pop_back();
    }
  }

  if ((closed && clean.size() < 3u) || (!closed && clean.size() < 2u))
  {
    return result;
  }

  // Step 2: Remove collinear forward-continuation vertices
  bool removedCollinear = true;
  while (removedCollinear && clean.size() >= 3u)
  {
    removedCollinear = false;
    const size_t n = clean.size();
    const size_t startIdx = closed ? 0u : 1u;
    const size_t endIdx = closed ? n : (n - 1u);
    for (size_t i = startIdx; i < endIdx; ++i)
    {
      const auto& prev = clean[(i + n - 1u) % n];
      const auto& curr = clean[i];
      const auto& next = clean[(i + 1u) % n];
      const auto dIn = curr - prev;
      const auto dOut = next - curr;
      const double lenIn = vm::length(dIn);
      const double lenOut = vm::length(dOut);
      if (lenIn < EpsPoint || lenOut < EpsPoint)
      {
        clean.erase(clean.begin() + static_cast<std::ptrdiff_t>(i));
        removedCollinear = true;
        break;
      }
      const double dotDir = vm::dot(dIn / lenIn, dOut / lenOut);
      if (dotDir > 1.0 - EpsZero)
      {
        clean.erase(clean.begin() + static_cast<std::ptrdiff_t>(i));
        removedCollinear = true;
        break;
      }
    }
  }

  const bool effectiveClosed = closed && clean.size() >= 3u;
  if (clean.size() < 2u)
  {
    return result;
  }

  const double width = params.width;
  const double r = width * 0.5;
  const double snapStep = effectiveCurveSnapGrid(grid, width);
  const double tauMin =
    (snapStep > 0.0) ? snapStep : std::clamp(0.125 * width, 0.5, 2.0);

  // Single piece case
  if (clean.size() == 2u && !effectiveClosed)
  {
    const auto delta = clean[1] - clean[0];
    const double len = vm::length(delta);
    if (len < EpsPoint)
    {
      return result;
    }
    const auto t = delta / len;
    const auto l = vm::vec2d{-t.y(), t.x()};

    auto quad = std::vector<vm::vec2d>{
      snap2D(clean[0] - r * l, frame, snapStep),
      snap2D(clean[1] - r * l, frame, snapStep),
      snap2D(clean[1] + r * l, frame, snapStep),
      snap2D(clean[0] + r * l, frame, snapStep),
    };
    emitPolygon(std::move(quad), frame, result);
    return result;
  }

  // Multi-segment case
  const size_t m = clean.size();
  const size_t segCount = effectiveClosed ? m : (m - 1u);

  auto segs = std::vector<SegmentInfo>(segCount);
  for (size_t i = 0u; i < segCount; ++i)
  {
    auto& seg = segs[i];
    seg.a = clean[i];
    seg.b = clean[(i + 1u) % m];
    const auto d = seg.b - seg.a;
    seg.length = vm::length(d);
    if (seg.length > EpsZero)
    {
      seg.t = d / seg.length;
      seg.l = vm::vec2d{-seg.t.y(), seg.t.x()};
    }
  }

  auto corners = std::vector<CornerInfo>(m);
  for (size_t k = 0u; k < m; ++k)
  {
    if (!effectiveClosed && (k == 0u || k + 1u == m))
    {
      continue;
    }

    auto& corner = corners[k];
    corner.active = true;
    corner.inSeg = (k + m - 1u) % m;
    corner.outSeg = k;
    corner.p = clean[k];

    const auto& t0 = segs[corner.inSeg].t;
    const auto& l0 = segs[corner.inSeg].l;
    const auto& t1 = segs[corner.outSeg].t;
    const auto& l1 = segs[corner.outSeg].l;

    const double c = cross2D(t0, t1);
    const double d = std::clamp(vm::dot(t0, t1), -1.0, 1.0);
    corner.theta = std::atan2(std::abs(c), d);
    corner.s = (c >= 0.0) ? 1.0 : -1.0;

    corner.nIn0 = corner.s * l0;
    corner.nOut0 = -corner.s * l0;
    corner.nIn1 = corner.s * l1;
    corner.nOut1 = -corner.s * l1;

    const auto diff = t0 - t1;
    const double diffLen = vm::length(diff);
    corner.bOut = (diffLen > EpsZero) ? (diff / diffLen) : corner.nOut0;

    const auto sum = t0 + t1;
    const double sumLen = vm::length(sum);
    corner.bSep =
      (corner.theta < vm::Cd::pi() - EpsZero && sumLen > EpsZero) ? (sum / sumLen)
                                                                  : corner.nIn0;

    corner.uRaw = (corner.theta < vm::Cd::pi() - EpsZero)
                    ? (r * std::tan(corner.theta * 0.5))
                    : std::numeric_limits<double>::infinity();

    if (corner.theta <= SharpAngleCutoff)
    {
      corner.uTarget = r * std::tan(corner.theta * 0.5);
    }
    else
    {
      corner.uTarget = r / std::tan(corner.theta * 0.25);
    }

    corner.u = corner.uTarget;
  }

  // Initialize per-segment endpoint setbacks
  for (size_t i = 0u; i < segCount; ++i)
  {
    const size_t kStart = i;
    const size_t kEnd = (i + 1u) % m;
    segs[i].uStart = corners[kStart].active ? corners[kStart].uTarget : 0.0;
    segs[i].uEnd = corners[kEnd].active ? corners[kEnd].uTarget : 0.0;
  }

  // Short-segment budget clamping & symmetry enforcement (converges in <= 3 passes)
  for (int pass = 0; pass < 3; ++pass)
  {
    bool changed = false;
    for (size_t i = 0u; i < segCount; ++i)
    {
      auto& seg = segs[i];
      const double uSum = seg.uStart + seg.uEnd;
      if (uSum <= EpsZero)
      {
        continue;
      }

      if (uSum > seg.length)
      {
        const double scale = seg.length / uSum;
        seg.uStart *= scale;
        seg.uEnd *= scale;
        changed = true;
      }
      else
      {
        const double rem = seg.length - uSum;
        if (rem > EpsZero && rem < tauMin && seg.length >= tauMin)
        {
          const double targetSum = std::max(0.0, seg.length - tauMin);
          const double scale = targetSum / uSum;
          seg.uStart *= scale;
          seg.uEnd *= scale;
          changed = true;
        }
      }
    }

    for (size_t k = 0u; k < m; ++k)
    {
      if (!corners[k].active)
      {
        continue;
      }
      auto& corner = corners[k];
      const double uSym =
        std::min(segs[corner.inSeg].uEnd, segs[corner.outSeg].uStart);
      if (std::abs(uSym - corner.u) > 1e-9)
      {
        changed = true;
      }
      corner.u = uSym;
      segs[corner.inSeg].uEnd = uSym;
      segs[corner.outSeg].uStart = uSym;
    }

    if (!changed)
    {
      break;
    }
  }

  // Compute corner geometry and snap every shared corner vertex ONCE
  for (size_t k = 0u; k < m; ++k)
  {
    if (!corners[k].active)
    {
      continue;
    }

    auto& corner = corners[k];
    const auto& inSeg = segs[corner.inSeg];
    const auto& outSeg = segs[corner.outSeg];

    corner.clamped = (corner.u < corner.uRaw - EpsZero);
    const double cotHalf = (corner.theta < vm::Cd::pi() - EpsZero)
                             ? (1.0 / std::tan(corner.theta * 0.5))
                             : 0.0;
    corner.rho = std::clamp(corner.u * cotHalf, 0.0, r);
    corner.R = r + corner.rho;

    corner.I_raw = corner.p - corner.u * inSeg.t + corner.rho * corner.nIn0;
    corner.O0_raw = corner.p - corner.u * inSeg.t + r * corner.nOut0;
    corner.O1_raw = corner.p + corner.u * outSeg.t + r * corner.nOut1;

    const double cosHalf = std::cos(corner.theta * 0.5);
    if (corner.theta <= SharpAngleCutoff && cosHalf > EpsZero)
    {
      corner.hasMitre = true;
      corner.M_raw = corner.p + (r / cosHalf) * corner.bOut;
      corner.M_s = snap2D(corner.M_raw, frame, snapStep);
    }

    if (corner.theta < vm::Cd::pi() - EpsZero && cosHalf > EpsZero)
    {
      corner.hasInnerMitre = true;
      corner.I_inner_raw = corner.p - (r / cosHalf) * corner.bOut;
      corner.I_inner_s = snap2D(corner.I_inner_raw, frame, snapStep);
    }

    corner.I_s = snap2D(corner.I_raw, frame, snapStep);
    corner.O0_s = snap2D(corner.O0_raw, frame, snapStep);
    corner.O1_s = snap2D(corner.O1_raw, frame, snapStep);

    // Shallow-bend / thin-corner merge check (unclamped bends with ample straight pieces)
    const size_t faces90 = std::max<size_t>(1u, params.facesPer90);
    const double minCornerAngle =
      0.5 * (vm::Cd::half_pi() / static_cast<double>(faces90));
    const double cTotal = 2.0 * corner.R * std::sin(corner.theta * 0.5);
    const double remIn = inSeg.length - inSeg.uStart - inSeg.uEnd;
    const double remOut = outSeg.length - outSeg.uStart - outSeg.uEnd;

    bool snappedTooNarrow = false;
    if (snapStep > 0.0)
    {
      const auto v0s = corner.O0_s - corner.I_s;
      const auto v1s = corner.O1_s - corner.I_s;
      if (vm::squared_length(v0s) <= 1e-10 || vm::squared_length(v1s) <= 1e-10)
      {
        snappedTooNarrow = true;
      }
      else
      {
        const double snappedAngle =
          std::atan2(corner.s * cross2D(v0s, v1s), vm::dot(v0s, v1s));
        snappedTooNarrow = snappedAngle < minCornerAngle;
      }
    }

    if (
      corner.theta <= SharpAngleCutoff && !corner.clamped && corner.hasMitre
      && (cTotal < tauMin || corner.theta < minCornerAngle || snappedTooNarrow)
      && remIn >= tauMin - EpsZero && remOut >= tauMin - EpsZero)
    {
      corner.mergedMitre = true;
      // For MergedMitre, I_raw == I_inner_raw = P - (r / cos(theta/2)) * bOut
      corner.I_raw = corner.p - (r / cosHalf) * corner.bOut;
      corner.I_s = snap2D(corner.I_raw, frame, snapStep);
    }

    if (corner.hasInnerMitre && !corner.clamped)
    {
      // Unclamped inner mitre coincides with I_k: share exact snapped point
      corner.I_inner_s = corner.I_s;
    }
  }

  // Emit straight segment polygons (with exact bisector clip when corners are clamped)
  for (size_t i = 0u; i < segCount; ++i)
  {
    const auto& seg = segs[i];
    const size_t kStart = i;
    const size_t kEnd = (i + 1u) % m;
    const auto& startCorner = corners[kStart];
    const auto& endCorner = corners[kEnd];

    const double remLen = seg.length - seg.uStart - seg.uEnd;
    const bool hasMergedEnd =
      (startCorner.active && startCorner.mergedMitre)
      || (endCorner.active && endCorner.mergedMitre);
    if (!hasMergedEnd && remLen <= EpsZero)
    {
      continue;
    }

    // Base endpoints in exact 2D (right = -l, left = +l)
    vm::vec2d startRight;
    vm::vec2d startLeft;
    if (!startCorner.active)
    {
      startRight = seg.a - r * seg.l;
      startLeft = seg.a + r * seg.l;
    }
    else if (startCorner.mergedMitre)
    {
      if (startCorner.s > 0.0)
      {
        startRight = startCorner.M_raw;
        startLeft = startCorner.I_raw;
      }
      else
      {
        startRight = startCorner.I_raw;
        startLeft = startCorner.M_raw;
      }
    }
    else
    {
      const auto iFull = seg.a + startCorner.u * seg.t + r * startCorner.nIn1;
      if (startCorner.s > 0.0)
      {
        startRight = startCorner.O1_raw;
        startLeft = iFull;
      }
      else
      {
        startRight = iFull;
        startLeft = startCorner.O1_raw;
      }
    }

    vm::vec2d endRight;
    vm::vec2d endLeft;
    if (!endCorner.active)
    {
      endRight = seg.b - r * seg.l;
      endLeft = seg.b + r * seg.l;
    }
    else if (endCorner.mergedMitre)
    {
      if (endCorner.s > 0.0)
      {
        endRight = endCorner.M_raw;
        endLeft = endCorner.I_raw;
      }
      else
      {
        endRight = endCorner.I_raw;
        endLeft = endCorner.M_raw;
      }
    }
    else
    {
      const auto iFull = seg.b - endCorner.u * seg.t + r * endCorner.nIn0;
      if (endCorner.s > 0.0)
      {
        endRight = endCorner.O0_raw;
        endLeft = iFull;
      }
      else
      {
        endRight = iFull;
        endLeft = endCorner.O0_raw;
      }
    }

    auto rawPoly = std::vector<vm::vec2d>{startRight, endRight, endLeft, startLeft};

    // Bisector clip for clamped corners so adjacent straight pieces meet flush
    if (
      startCorner.active && !startCorner.mergedMitre && startCorner.clamped
      && startCorner.theta < vm::Cd::pi() - EpsZero)
    {
      rawPoly = clipPolygonHalfPlane(rawPoly, startCorner.p, startCorner.bSep, true);
    }
    if (
      endCorner.active && !endCorner.mergedMitre && endCorner.clamped
      && endCorner.theta < vm::Cd::pi() - EpsZero)
    {
      rawPoly = clipPolygonHalfPlane(rawPoly, endCorner.p, endCorner.bSep, false);
    }

    if (rawPoly.size() < 3u)
    {
      continue;
    }

    auto sharedVertices = std::vector<VertexPair>{};
    sharedVertices.reserve(10u);
    appendSharedVertices(startCorner, sharedVertices);
    appendSharedVertices(endCorner, sharedVertices);

    auto snappedPoly = std::vector<vm::vec2d>{};
    snappedPoly.reserve(rawPoly.size());
    for (const auto& v : rawPoly)
    {
      snappedPoly.push_back(snapSharedOrGrid(v, sharedVertices, frame, snapStep));
    }

    emitPolygon(std::move(snappedPoly), frame, result);
  }

  // Emit corner polygons (for non-merged corners)
  for (size_t k = 0u; k < m; ++k)
  {
    const auto& corner = corners[k];
    if (!corner.active || corner.mergedMitre)
    {
      continue;
    }

    if (params.cornerStyle == CurveCornerStyle::Square)
    {
      if (corner.theta <= SharpAngleCutoff && corner.hasMitre)
      {
        auto quad = corner.s > 0.0
                      ? std::vector<vm::vec2d>{corner.I_s, corner.O0_s, corner.M_s, corner.O1_s}
                      : std::vector<vm::vec2d>{corner.I_s, corner.O1_s, corner.M_s, corner.O0_s};
        emitPolygon(std::move(quad), frame, result);
      }
      else
      {
        const auto& t0 = segs[corner.inSeg].t;
        const auto& t1 = segs[corner.outSeg].t;
        const double lamCap = r * std::tan(corner.theta * 0.25);
        const auto m0 = snap2D(corner.p + r * corner.nOut0 + lamCap * t0, frame, snapStep);
        const auto m1 = snap2D(corner.p + r * corner.nOut1 - lamCap * t1, frame, snapStep);

        auto pent = corner.s > 0.0
                      ? std::vector<vm::vec2d>{corner.I_s, corner.O0_s, m0, m1, corner.O1_s}
                      : std::vector<vm::vec2d>{corner.I_s, corner.O1_s, m1, m0, corner.O0_s};
        emitPolygon(std::move(pent), frame, result);
      }
      continue;
    }

    // CornerStyle::Rounded: fan about inner corner point I_k
    const size_t faces90 = std::max<size_t>(1u, params.facesPer90);
    const double rawFaces =
      static_cast<double>(faces90) * (2.0 * corner.theta / vm::Cd::pi());
    const size_t minK = (corner.theta > vm::to_radians(165.0)) ? 2u : 1u;
    size_t kCount = std::max(minK, static_cast<size_t>(std::floor(rawFaces + 0.5)));

    const double chord =
      2.0 * corner.R * std::sin(corner.theta / (2.0 * static_cast<double>(kCount)));
    if (chord < tauMin && corner.R > EpsZero)
    {
      const double ratio = std::min(1.0, tauMin / (2.0 * corner.R));
      const double minAngle = 2.0 * std::asin(ratio);
      if (minAngle > EpsZero)
      {
        const size_t maxK = static_cast<size_t>(std::floor(corner.theta / minAngle));
        kCount = std::max(minK, std::min(kCount, maxK));
      }
      else
      {
        kCount = minK;
      }
    }

    const double phi0 = std::atan2(corner.nOut0.y(), corner.nOut0.x());
    const double dPhi = corner.s * corner.theta / static_cast<double>(kCount);

    auto snappedArc = std::vector<vm::vec2d>{};
    snappedArc.reserve(kCount + 1u);
    snappedArc.push_back(corner.O0_s);
    for (size_t j = 1u; j < kCount; ++j)
    {
      const double phi = phi0 + static_cast<double>(j) * dPhi;
      const auto aRaw =
        corner.I_raw + corner.R * vm::vec2d{std::cos(phi), std::sin(phi)};
      snappedArc.push_back(snap2D(aRaw, frame, snapStep));
    }
    snappedArc.push_back(corner.O1_s);

    const auto v0 = corner.O0_s - corner.I_s;
    const auto vEnd = corner.O1_s - corner.I_s;
    if (vm::squared_length(v0) <= 1e-10 || vm::squared_length(vEnd) <= 1e-10)
    {
      continue;
    }

    // Step 1: Sector & monotonicity filter (keeping O0_s and O1_s fixed)
    auto filtered = std::vector<vm::vec2d>{};
    filtered.reserve(snappedArc.size());
    filtered.push_back(corner.O0_s);
    double lastAngle = 0.0;
    for (size_t j = 1u; j + 1u < snappedArc.size(); ++j)
    {
      const auto& pt = snappedArc[j];
      if (
        vm::squared_distance(pt, corner.O0_s) < 1e-12
        || vm::squared_distance(pt, corner.O1_s) < 1e-12
        || vm::squared_distance(pt, filtered.back()) < 1e-12)
      {
        continue;
      }
      const auto vj = pt - corner.I_s;
      if (
        corner.s * cross2D(v0, vj) <= EpsZero
        || corner.s * cross2D(vj, vEnd) <= EpsZero)
      {
        continue;
      }
      const double ang = std::atan2(corner.s * cross2D(v0, vj), vm::dot(v0, vj));
      if (ang <= lastAngle + EpsZero)
      {
        continue;
      }
      lastAngle = ang;
      filtered.push_back(pt);
    }
    filtered.push_back(corner.O1_s);

    // Step 2: Outer-chain convexification (Andrew/Graham pop removes dents & collinears)
    auto hull = std::vector<vm::vec2d>{};
    hull.reserve(filtered.size());
    for (const auto& q : filtered)
    {
      while (
        hull.size() >= 2u
        && corner.s
             * cross2D(
               hull[hull.size() - 1u] - hull[hull.size() - 2u],
               q - hull[hull.size() - 1u])
             <= EpsZero)
      {
        hull.pop_back();
      }
      hull.push_back(q);
    }

    // Step 3: Post-snap thin-wedge cleanup
    const auto isValidWedge = [&](const vm::vec2d& a, const vm::vec2d& b) {
      const double area = 0.5 * corner.s * cross2D(a - corner.I_s, b - corner.I_s);
      if (area < MinPolygonArea)
      {
        return false;
      }
      const double l0 = vm::distance(corner.I_s, a);
      const double l1 = vm::distance(a, b);
      const double l2 = vm::distance(b, corner.I_s);
      const double lMax = std::max(l0, std::max(l1, l2));
      return lMax > EpsZero && (2.0 * area / lMax) >= MinPolygonAltitude;
    };

    bool pruned = true;
    while (pruned && hull.size() >= 3u)
    {
      pruned = false;
      for (size_t j = 1u; j + 1u < hull.size(); ++j)
      {
        if (
          !isValidWedge(hull[j - 1u], hull[j])
          || !isValidWedge(hull[j], hull[j + 1u]))
        {
          hull.erase(hull.begin() + static_cast<std::ptrdiff_t>(j));
          pruned = true;
          break;
        }
      }
    }

    // Emit the entire rounded fan as one convex brush when (I_s, arc) is convex;
    // otherwise fall back to per-facet triangles.
    bool emittedSingleFan = false;
    if (hull.size() >= 2u)
    {
      auto fanPoly = std::vector<vm::vec2d>{};
      fanPoly.reserve(hull.size() + 1u);
      fanPoly.push_back(corner.I_s);
      if (corner.s > 0.0)
      {
        for (const auto& pt : hull)
        {
          fanPoly.push_back(pt);
        }
      }
      else
      {
        for (auto it = hull.rbegin(); it != hull.rend(); ++it)
        {
          fanPoly.push_back(*it);
        }
      }

      if (isConvexCcwPolygon(fanPoly))
      {
        emitPolygon(std::move(fanPoly), frame, result);
        emittedSingleFan = true;
      }
      else if (
        hull.size() >= 3u && std::abs(cross2D(v0, vEnd)) <= EpsZero
        && vm::dot(v0, vEnd) < 0.0)
      {
        auto capPoly = std::vector<vm::vec2d>{};
        capPoly.reserve(hull.size());
        if (corner.s > 0.0)
        {
          for (const auto& pt : hull)
          {
            capPoly.push_back(pt);
          }
        }
        else
        {
          for (auto it = hull.rbegin(); it != hull.rend(); ++it)
          {
            capPoly.push_back(*it);
          }
        }
        if (isConvexCcwPolygon(capPoly))
        {
          emitPolygon(std::move(capPoly), frame, result);
          emittedSingleFan = true;
        }
      }
    }

    if (!emittedSingleFan)
    {
      for (size_t j = 0u; j + 1u < hull.size(); ++j)
      {
        auto tri = corner.s > 0.0
                     ? std::vector<vm::vec2d>{corner.I_s, hull[j], hull[j + 1u]}
                     : std::vector<vm::vec2d>{corner.I_s, hull[j + 1u], hull[j]};
        emitPolygon(std::move(tri), frame, result);
      }
    }
  }

  return result;
}

vm::vec3d curveExtrudeDirection(
  const CurveExtrudeOrientation orientation, const vm::vec3d& orthogonalNormal)
{
  switch (orientation)
  {
  case CurveExtrudeOrientation::Orthogonal: {
    const double len = vm::length(orthogonalNormal);
    return len > EpsZero ? (orthogonalNormal / len) : vm::vec3d{0.0, 0.0, 1.0};
  }
  case CurveExtrudeOrientation::X:
    return vm::vec3d{1.0, 0.0, 0.0};
  case CurveExtrudeOrientation::Y:
    return vm::vec3d{0.0, 1.0, 0.0};
  case CurveExtrudeOrientation::Z:
    return vm::vec3d{0.0, 0.0, 1.0};
  }
  return vm::vec3d{0.0, 0.0, 1.0};
}

const char* curveExtrudeOrientationName(const CurveExtrudeOrientation orientation)
{
  switch (orientation)
  {
  case CurveExtrudeOrientation::Orthogonal:
    return "Orthogonal";
  case CurveExtrudeOrientation::X:
    return "X";
  case CurveExtrudeOrientation::Y:
    return "Y";
  case CurveExtrudeOrientation::Z:
    return "Z";
  }
  return "Orthogonal";
}

bool isCoplanarCurve(
  const std::vector<vm::vec3d>& points,
  const std::vector<vm::vec3d>& pointNormals,
  const vm::plane3d& plane)
{
  if (points.empty())
  {
    return true;
  }

  const double planeLen = vm::length(plane.normal);
  const auto planeNormal =
    planeLen > EpsZero ? (plane.normal / planeLen) : vm::vec3d{0.0, 0.0, 1.0};

  for (size_t i = 0u; i < points.size(); ++i)
  {
    if (std::abs(plane.point_distance(points[i])) > EpsPoint)
    {
      return false;
    }
    if (i < pointNormals.size())
    {
      const double nLen = vm::length(pointNormals[i]);
      if (nLen > EpsZero)
      {
        const auto n = pointNormals[i] / nLen;
        if (vm::distance(n, planeNormal) > EpsPoint)
        {
          return false;
        }
      }
    }
  }
  return true;
}

std::optional<vm::plane3d> findCoplanarCurvePlane(
  const std::vector<vm::vec3d>& points,
  const std::vector<vm::vec3d>& pointNormals,
  const std::vector<std::optional<vm::vec3d>>& pointSeamNormals,
  const vm::plane3d& referencePlane)
{
  if (points.empty())
  {
    return referencePlane;
  }

  const auto unitOrFallback = [](const vm::vec3d& n) {
    const double len = vm::length(n);
    return len > EpsZero ? (n / len) : vm::vec3d{0.0, 0.0, 1.0};
  };

  const auto isValidCommonPlane = [&](const vm::plane3d& candidate) {
    const double cLen = vm::length(candidate.normal);
    if (cLen <= EpsZero)
    {
      return false;
    }
    const auto cNorm = candidate.normal / cLen;
    const auto unitPlane = vm::plane3d{candidate.distance / cLen, cNorm};

    bool anyNormalPresent = false;
    bool anyAligned = false;

    for (size_t i = 0u; i < points.size(); ++i)
    {
      if (std::abs(unitPlane.point_distance(points[i])) > EpsPoint)
      {
        return false;
      }

      const bool hasSeam =
        i < pointSeamNormals.size() && pointSeamNormals[i].has_value()
        && vm::length(*pointSeamNormals[i]) > EpsZero;
      if (i < pointNormals.size() && vm::length(pointNormals[i]) > EpsZero)
      {
        anyNormalPresent = true;
        const auto ptNorm = vm::normalize(pointNormals[i]);
        if (vm::dot(ptNorm, cNorm) > 1.0 - EpsPoint)
        {
          anyAligned = true;
        }
        else if (!hasSeam)
        {
          return false;
        }
        else
        {
          const auto seamNorm = vm::normalize(*pointSeamNormals[i]);
          if (vm::dot(seamNorm, cNorm) <= 0.45)
          {
            return false;
          }
        }
      }
    }

    if (anyNormalPresent && !anyAligned)
    {
      return false;
    }
    return true;
  };

  // 1. Try reference plane first
  if (vm::length(referencePlane.normal) > EpsZero)
  {
    const auto refNorm = vm::normalize(referencePlane.normal);
    const auto normRef =
      vm::plane3d{referencePlane.distance / vm::length(referencePlane.normal), refNorm};
    if (isValidCommonPlane(normRef))
    {
      return normRef;
    }
  }

  // 2. Try each unique point face normal anchored at its point
  auto testedNormals = std::vector<vm::vec3d>{};
  if (vm::length(referencePlane.normal) > EpsZero)
  {
    testedNormals.push_back(vm::normalize(referencePlane.normal));
  }
  for (size_t i = 0u; i < points.size() && i < pointNormals.size(); ++i)
  {
    if (vm::length(pointNormals[i]) <= EpsZero)
    {
      continue;
    }
    const auto n = vm::normalize(pointNormals[i]);
    bool alreadyTested = false;
    for (const auto& prevN : testedNormals)
    {
      if (vm::dot(n, prevN) > 1.0 - EpsPoint)
      {
        alreadyTested = true;
        break;
      }
    }
    if (alreadyTested)
    {
      continue;
    }
    testedNormals.push_back(n);
    const auto candidate = vm::plane3d{points[i], n};
    if (isValidCommonPlane(candidate))
    {
      return candidate;
    }
  }

  // 3. If >= 3 points and no seam points (Steps 1-2 already tested all face normals),
  //    try plane through the best-conditioned non-collinear triple oriented with avg normal
  bool anySeamPresent = false;
  for (const auto& s : pointSeamNormals)
  {
    if (s.has_value() && vm::length(*s) > EpsZero)
    {
      anySeamPresent = true;
      break;
    }
  }

  if (points.size() >= 3u && !anySeamPresent)
  {
    auto avgNormal = vm::vec3d::zero();
    for (const auto& n : pointNormals)
    {
      if (vm::length(n) > EpsZero)
      {
        avgNormal = avgNormal + vm::normalize(n);
      }
    }
    const auto orientRef = vm::length(avgNormal) > EpsZero
                             ? vm::normalize(avgNormal)
                             : unitOrFallback(referencePlane.normal);

    double bestAlt = 1e-2;
    std::optional<vm::plane3d> bestPlane;
    for (size_t i = 0u; i < points.size(); ++i)
    {
      for (size_t j = i + 1u; j < points.size(); ++j)
      {
        const auto e1 = points[j] - points[i];
        const double len1 = vm::length(e1);
        if (len1 <= EpsPoint)
        {
          continue;
        }
        for (size_t k = j + 1u; k < points.size(); ++k)
        {
          const auto e2 = points[k] - points[i];
          const double len2 = vm::length(e2);
          if (len2 <= EpsPoint)
          {
            continue;
          }
          const auto cr = vm::cross(e1, e2);
          const double crLen = vm::length(cr);
          const double scaledAlt = crLen / std::max(len1, len2);
          if (scaledAlt > bestAlt)
          {
            auto triN = cr / crLen;
            if (vm::dot(triN, orientRef) < 0.0)
            {
              triN = -triN;
            }
            bestAlt = scaledAlt;
            bestPlane = vm::plane3d{points[i], triN};
          }
        }
      }
    }

    if (bestPlane && isValidCommonPlane(*bestPlane))
    {
      return *bestPlane;
    }
  }

  return std::nullopt;
}

namespace
{

vm::vec3d safeUnitNormal(const vm::vec3d& n)
{
  const double len = vm::length(n);
  return len > EpsZero ? (n / len) : vm::vec3d{0.0, 0.0, 1.0};
}

vm::vec3d perpendicularUnit(const vm::vec3d& dir)
{
  const auto ref =
    (std::abs(dir.z()) < 0.9) ? vm::vec3d{0.0, 0.0, 1.0} : vm::vec3d{1.0, 0.0, 0.0};
  const auto c = vm::cross(ref, dir);
  const double len = vm::length(c);
  return len > EpsZero ? (c / len) : vm::vec3d{0.0, 1.0, 0.0};
}

vm::vec3d computeSurfaceSide(
  const vm::vec3d& normal, const vm::vec3d& tangent, const vm::vec3d& fallbackNormal)
{
  const auto c0 = vm::cross(normal, tangent);
  const double len0 = vm::length(c0);
  if (len0 > 1e-4)
  {
    return c0 / len0;
  }

  const auto c1 = vm::cross(fallbackNormal, tangent);
  const double len1 = vm::length(c1);
  if (len1 > 1e-4)
  {
    return c1 / len1;
  }

  return perpendicularUnit(tangent);
}

vm::vec3d polygonNewellNormal(const std::vector<vm::vec3d>& verts)
{
  auto normal = vm::vec3d::zero();
  const size_t n = verts.size();
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& a = verts[i];
    const auto& b = verts[(i + 1u) % n];
    normal[0] += (a.y() - b.y()) * (a.z() + b.z());
    normal[1] += (a.z() - b.z()) * (a.x() + b.x());
    normal[2] += (a.x() - b.x()) * (a.y() + b.y());
  }
  return normal;
}

double tetrahedronVolume(
  const vm::vec3d& p0, const vm::vec3d& p1, const vm::vec3d& p2, const vm::vec3d& p3)
{
  return std::abs(vm::dot(vm::cross(p1 - p0, p2 - p0), p3 - p0)) / 6.0;
}

double triangleArea3D(const vm::vec3d& a, const vm::vec3d& b, const vm::vec3d& c)
{
  return 0.5 * vm::length(vm::cross(b - a, c - a));
}

double triangleMinAltitude3D(const vm::vec3d& a, const vm::vec3d& b, const vm::vec3d& c)
{
  const double area = triangleArea3D(a, b, c);
  const double maxEdge = std::max(
    vm::distance(a, b), std::max(vm::distance(b, c), vm::distance(c, a)));
  return maxEdge > EpsZero ? (2.0 * area / maxEdge) : 0.0;
}

bool isValidRibbonQuad(const std::vector<vm::vec3d>& verts)
{
  if (verts.size() != 4u)
  {
    return false;
  }
  const auto rawN = polygonNewellNormal(verts);
  const double nLen = vm::length(rawN);
  if (nLen < 0.5)
  {
    return false;
  }
  const auto polyN = rawN / nLen;
  for (size_t i = 0u; i < 4u; ++i)
  {
    const auto e0 = verts[(i + 1u) % 4u] - verts[i];
    const auto e1 = verts[(i + 2u) % 4u] - verts[(i + 1u) % 4u];
    if (vm::length(e0) <= EpsZero || vm::length(e1) <= EpsZero)
    {
      return false;
    }
    if (vm::dot(vm::cross(e0, e1), polyN) <= 0.0)
    {
      return false;
    }
  }
  return true;
}

} // namespace

std::vector<CurveSurfacePiece> buildSurfaceTrackedCurveRibbon(
  const std::vector<vm::vec3d>& points,
  const std::vector<vm::vec3d>& pointNormals,
  const bool closed,
  const CurveShapeParameters& params)
{
  auto pieces = std::vector<CurveSurfacePiece>{};
  if (points.size() < 2u || params.width <= 0.0)
  {
    return pieces;
  }

  // Deduplicate consecutive near-identical points while preserving their normals
  auto dedupPts = std::vector<vm::vec3d>{};
  auto dedupNorms = std::vector<vm::vec3d>{};
  dedupPts.reserve(points.size());
  dedupNorms.reserve(points.size());
  const double epsPtSq = EpsPoint * EpsPoint;

  for (size_t i = 0u; i < points.size(); ++i)
  {
    if (!vm::is_finite(points[i]))
    {
      continue;
    }
    const auto n = (i < pointNormals.size() && vm::is_finite(pointNormals[i]))
                     ? safeUnitNormal(pointNormals[i])
                     : vm::vec3d{0.0, 0.0, 1.0};
    if (dedupPts.empty() || vm::squared_distance(dedupPts.back(), points[i]) >= epsPtSq)
    {
      dedupPts.push_back(points[i]);
      dedupNorms.push_back(n);
    }
  }

  if (closed)
  {
    while (
      dedupPts.size() >= 2u
      && vm::squared_distance(dedupPts.back(), dedupPts.front()) < epsPtSq)
    {
      dedupPts.pop_back();
      dedupNorms.pop_back();
    }
  }

  if (dedupPts.size() < 2u)
  {
    return pieces;
  }

  // Collapse consecutive coplanar micro-segments while preserving creases, endpoints & loop topology
  const double minSegmentLen = std::clamp(params.width * 0.05, 0.5, 2.0);
  auto cleanPts = std::vector<vm::vec3d>{};
  auto cleanNorms = std::vector<vm::vec3d>{};
  cleanPts.reserve(dedupPts.size());
  cleanNorms.reserve(dedupNorms.size());

  cleanPts.push_back(dedupPts.front());
  cleanNorms.push_back(dedupNorms.front());

  if (closed)
  {
    for (size_t i = 1u; i < dedupPts.size(); ++i)
    {
      const bool sameFace = vm::dot(cleanNorms.back(), dedupNorms[i]) > 0.999;
      if (!sameFace || vm::distance(cleanPts.back(), dedupPts[i]) >= minSegmentLen)
      {
        cleanPts.push_back(dedupPts[i]);
        cleanNorms.push_back(dedupNorms[i]);
      }
    }
    while (
      cleanPts.size() > 3u
      && vm::dot(cleanNorms.back(), cleanNorms.front()) > 0.999
      && vm::distance(cleanPts.back(), cleanPts.front()) < minSegmentLen)
    {
      cleanPts.pop_back();
      cleanNorms.pop_back();
    }
    if (cleanPts.size() < 3u && dedupPts.size() >= 3u)
    {
      cleanPts = dedupPts;
      cleanNorms = dedupNorms;
    }
  }
  else
  {
    for (size_t i = 1u; i + 1u < dedupPts.size(); ++i)
    {
      const bool sameFace = vm::dot(cleanNorms.back(), dedupNorms[i]) > 0.999;
      if (!sameFace || vm::distance(cleanPts.back(), dedupPts[i]) >= minSegmentLen)
      {
        cleanPts.push_back(dedupPts[i]);
        cleanNorms.push_back(dedupNorms[i]);
      }
    }
    if (
      cleanPts.size() >= 2u
      && vm::dot(cleanNorms.back(), dedupNorms.back()) > 0.999
      && vm::distance(cleanPts.back(), dedupPts.back()) < minSegmentLen)
    {
      cleanPts.back() = dedupPts.back();
      cleanNorms.back() = dedupNorms.back();
    }
    else if (vm::squared_distance(cleanPts.back(), dedupPts.back()) >= epsPtSq)
    {
      cleanPts.push_back(dedupPts.back());
      cleanNorms.push_back(dedupNorms.back());
    }
  }

  // Collapse near-collinear jitter points on the same flat surface
  bool removedJitter = true;
  while (removedJitter && cleanPts.size() >= (closed ? 4u : 3u))
  {
    removedJitter = false;
    const size_t n = cleanPts.size();
    const size_t startIdx = closed ? 0u : 1u;
    const size_t endIdx = closed ? n : (n - 1u);
    for (size_t i = startIdx; i < endIdx; ++i)
    {
      const size_t prevIdx = (i + n - 1u) % n;
      const size_t nextIdx = (i + 1u) % n;
      const auto dIn = cleanPts[i] - cleanPts[prevIdx];
      const auto dOut = cleanPts[nextIdx] - cleanPts[i];
      const double lenIn = vm::length(dIn);
      const double lenOut = vm::length(dOut);
      if (lenIn <= EpsZero || lenOut <= EpsZero)
      {
        cleanPts.erase(cleanPts.begin() + static_cast<std::ptrdiff_t>(i));
        cleanNorms.erase(cleanNorms.begin() + static_cast<std::ptrdiff_t>(i));
        removedJitter = true;
        break;
      }
      const auto tIn = dIn / lenIn;
      const auto tOut = dOut / lenOut;
      const auto& nPrev = cleanNorms[prevIdx];
      const auto& nCurr = cleanNorms[i];
      const auto& nNext = cleanNorms[nextIdx];
      if (
        vm::dot(tIn, tOut) > 0.9994 && vm::dot(nPrev, nCurr) > 0.9994
        && vm::dot(nCurr, nNext) > 0.9994 && std::abs(vm::dot(tIn, nCurr)) < 0.05
        && std::abs(vm::dot(tOut, nCurr)) < 0.05)
      {
        cleanPts.erase(cleanPts.begin() + static_cast<std::ptrdiff_t>(i));
        cleanNorms.erase(cleanNorms.begin() + static_cast<std::ptrdiff_t>(i));
        removedJitter = true;
        break;
      }
    }
  }

  const bool effectiveClosed = closed && cleanPts.size() >= 3u;
  if (cleanPts.size() < 2u)
  {
    return pieces;
  }

  const size_t m = cleanPts.size();
  const size_t segCount = effectiveClosed ? m : (m - 1u);
  const double r = params.width * 0.5;

  struct SurfaceSegment
  {
    vm::vec3d a;
    vm::vec3d b;
    double length = 0.0;
    vm::vec3d t;
    vm::vec3d nStart;
    vm::vec3d nEnd;
    vm::vec3d nSeg;
    vm::vec3d sideStart;
    vm::vec3d sideEnd;
    vm::vec3d halfStart;
    vm::vec3d halfEnd;
    double uStart = 0.0;
    double uEnd = 0.0;
  };

  auto segs = std::vector<SurfaceSegment>(segCount);
  double frameSign = 1.0;
  for (size_t i = 0u; i < segCount; ++i)
  {
    auto& seg = segs[i];
    const size_t nextIdx = (i + 1u) % m;
    seg.a = cleanPts[i];
    seg.b = cleanPts[nextIdx];
    const auto d = seg.b - seg.a;
    seg.length = vm::length(d);
    if (seg.length <= EpsZero)
    {
      continue;
    }
    seg.t = d / seg.length;
    seg.nStart = cleanNorms[i];
    seg.nEnd = cleanNorms[nextIdx];

    const auto nSum = seg.nStart + seg.nEnd;
    seg.nSeg = vm::length(nSum) > EpsZero ? vm::normalize(nSum) : perpendicularUnit(seg.t);

    seg.sideStart = frameSign * computeSurfaceSide(seg.nStart, seg.t, seg.nSeg);
    seg.sideEnd = frameSign * computeSurfaceSide(seg.nEnd, seg.t, seg.nSeg);
    if (vm::dot(seg.sideStart, seg.sideEnd) < 0.0)
    {
      seg.sideEnd = -seg.sideEnd;
      frameSign = -frameSign;
    }

    seg.halfStart = seg.sideStart * r;
    seg.halfEnd = seg.sideEnd * r;
  }

  struct RoundedJoint
  {
    bool active = false;
    vm::vec3d normal;
    std::vector<vm::vec3d> fanVerts;
  };
  auto roundedJoints = std::vector<RoundedJoint>(m);
  const size_t faces90 = std::max<size_t>(1u, params.facesPer90);
  const double minFanArea2 = std::min(0.5, 0.25 * r * r);

  // Resolve interior joints (miter/bisect across folds and optionally fan rounded in-plane corners)
  for (size_t k = 0u; k < m; ++k)
  {
    if (!effectiveClosed && (k == 0u || k + 1u == m))
    {
      continue;
    }

    const size_t inIdx = (k + m - 1u) % m;
    const size_t outIdx = k;
    auto& inSeg = segs[inIdx];
    auto& outSeg = segs[outIdx];
    if (inSeg.length <= EpsZero || outSeg.length <= EpsZero)
    {
      continue;
    }

    const auto& nk = cleanNorms[k];
    const double dotT = std::clamp(vm::dot(inSeg.t, outSeg.t), -1.0, 1.0);
    const double theta = std::acos(dotT);

    // Check for an in-plane rounded turn on a locally flat surface patch
    if (
      params.cornerStyle == CurveCornerStyle::Rounded
      && std::abs(vm::dot(inSeg.t, nk)) < 0.15 && std::abs(vm::dot(outSeg.t, nk)) < 0.15
      && theta > vm::to_radians(15.0) && theta < vm::to_radians(165.0))
    {
      const double uDesired = r * std::tan(theta * 0.5);
      const double uMax = 0.4 * std::min(inSeg.length, outSeg.length);
      if (uDesired > EpsPoint && uDesired <= uMax)
      {
        const auto inLeft = computeSurfaceSide(nk, inSeg.t, inSeg.nSeg);
        const auto outLeft = computeSurfaceSide(nk, outSeg.t, outSeg.nSeg);
        const double jointSign = (vm::dot(inSeg.sideEnd, inLeft) >= 0.0) ? 1.0 : -1.0;
        const double turnSign =
          (vm::dot(vm::cross(inSeg.t, outSeg.t), nk) >= 0.0) ? 1.0 : -1.0;
        const auto pIn = cleanPts[k] - uDesired * inSeg.t;
        const auto pOut = cleanPts[k] + uDesired * outSeg.t;
        const auto innerPt = pIn + (turnSign * r) * inLeft;
        const auto outerStart = pIn - (turnSign * r) * inLeft;
        const auto outerEnd = pOut - (turnSign * r) * outLeft;

        // Validate fan polygon BEFORE shortening segments so a degenerate fan never leaves a gap
        const auto uVec = outerStart - innerPt;
        const double radius = vm::length(uVec);
        const auto uDir = radius > EpsPoint ? (uVec / radius) : vm::vec3d::zero();
        const auto vCross = vm::cross(nk, uDir);
        const double vLen = vm::length(vCross);
        if (radius > EpsPoint && vLen > EpsZero)
        {
          const auto vDir = (vCross / vLen) * turnSign;
          const double rawFaces =
            static_cast<double>(faces90) * (2.0 * theta / vm::Cd::pi());
          const size_t kCount =
            std::max<size_t>(1u, static_cast<size_t>(std::floor(rawFaces + 0.5)));

          auto fanVerts = std::vector<vm::vec3d>{};
          fanVerts.reserve(kCount + 2u);
          fanVerts.push_back(innerPt);
          if (turnSign > 0.0)
          {
            fanVerts.push_back(outerStart);
            for (size_t j = 1u; j < kCount; ++j)
            {
              const double phi =
                theta * static_cast<double>(j) / static_cast<double>(kCount);
              fanVerts.push_back(
                innerPt + radius * (std::cos(phi) * uDir + std::sin(phi) * vDir));
            }
            fanVerts.push_back(outerEnd);
          }
          else
          {
            fanVerts.push_back(outerEnd);
            for (size_t j = kCount; j > 1u; --j)
            {
              const double phi =
                theta * static_cast<double>(j - 1u) / static_cast<double>(kCount);
              fanVerts.push_back(
                innerPt + radius * (std::cos(phi) * uDir + std::sin(phi) * vDir));
            }
            fanVerts.push_back(outerStart);
          }

          if (vm::length(polygonNewellNormal(fanVerts)) >= minFanArea2)
          {
            inSeg.uEnd = uDesired;
            outSeg.uStart = uDesired;
            inSeg.halfEnd = (jointSign * r) * inLeft;
            outSeg.halfStart = (jointSign * r) * outLeft;
            roundedJoints[k] = RoundedJoint{true, nk, std::move(fanVerts)};
            continue;
          }
        }
      }
    }

    // Miter/bisect cross-section so adjacent segments meet flush along a shared edge
    const double sideDot = vm::dot(inSeg.sideEnd, outSeg.sideStart);
    if (sideDot > -0.5)
    {
      const auto bisSum = inSeg.sideEnd + outSeg.sideStart;
      const double bisLen = vm::length(bisSum);
      if (bisLen > EpsZero)
      {
        const auto bisDir = bisSum / bisLen;
        const double cosHalf = std::max(0.5, vm::dot(bisDir, inSeg.sideEnd));
        const auto jointHalf = bisDir * (r / cosHalf);
        inSeg.halfEnd = jointHalf;
        outSeg.halfStart = jointHalf;
      }
    }
  }

  // Keep miter fallback symmetric across shared non-rounded joints so unclamping one
  // segment does not create an asymmetric seam against its neighbor.
  for (size_t i = 0u; i < segCount; ++i)
  {
    auto& seg = segs[i];
    if (seg.length <= EpsZero || seg.uStart + seg.uEnd >= seg.length - EpsPoint)
    {
      continue;
    }
    const auto aPt = seg.a + seg.uStart * seg.t;
    const auto bPt = seg.b - seg.uEnd * seg.t;
    const auto quadVerts = std::vector<vm::vec3d>{
      aPt - seg.halfStart,
      bPt - seg.halfEnd,
      bPt + seg.halfEnd,
      aPt + seg.halfStart,
    };
    if (!isValidRibbonQuad(quadVerts))
    {
      seg.halfStart = seg.sideStart * r;
      seg.halfEnd = seg.sideEnd * r;
      if ((effectiveClosed || i > 0u) && !roundedJoints[i].active)
      {
        const size_t prevIdx = (i + segCount - 1u) % segCount;
        segs[prevIdx].halfEnd = segs[prevIdx].sideEnd * r;
      }
      const size_t nextVert = (i + 1u) % m;
      if ((effectiveClosed || i + 1u < segCount) && !roundedJoints[nextVert].active)
      {
        const size_t nextIdx = (i + 1u) % segCount;
        segs[nextIdx].halfStart = segs[nextIdx].sideStart * r;
      }
    }
  }

  pieces.reserve(segCount + m);

  // Emit segment ribbon quads
  for (size_t i = 0u; i < segCount; ++i)
  {
    const auto& seg = segs[i];
    if (seg.length <= EpsZero || seg.uStart + seg.uEnd >= seg.length - EpsPoint)
    {
      continue;
    }

    const auto aPt = seg.a + seg.uStart * seg.t;
    const auto bPt = seg.b - seg.uEnd * seg.t;

    auto quadVerts = std::vector<vm::vec3d>{
      aPt - seg.halfStart,
      bPt - seg.halfEnd,
      bPt + seg.halfEnd,
      aPt + seg.halfStart,
    };
    if (!isValidRibbonQuad(quadVerts))
    {
      continue;
    }

    auto piece = CurveSurfacePiece{};
    piece.baseVertices = std::move(quadVerts);
    piece.vertexNormals = {
      seg.nStart,
      seg.nEnd,
      seg.nEnd,
      seg.nStart,
    };
    pieces.push_back(std::move(piece));
  }

  // Emit validated rounded in-plane corner fans
  for (size_t k = 0u; k < m; ++k)
  {
    auto& joint = roundedJoints[k];
    if (!joint.active || joint.fanVerts.size() < 3u)
    {
      continue;
    }

    auto piece = CurveSurfacePiece{};
    piece.vertexNormals.assign(joint.fanVerts.size(), joint.normal);
    piece.baseVertices = std::move(joint.fanVerts);
    pieces.push_back(std::move(piece));
  }

  return pieces;
}

CurveSurfaceBrushBuildResult buildSurfaceTrackedCurveBrushes(
  const std::vector<CurveSurfacePiece>& pieces,
  const CurveShapeParameters& params,
  const double extrudeHeight,
  const mdl::BrushBuilder& builder,
  const std::string& materialName)
{
  auto result = CurveSurfaceBrushBuildResult{};
  constexpr double MinExtrudeHeight = 0.25;
  if (pieces.empty() || std::abs(extrudeHeight) < MinExtrudeHeight)
  {
    return result;
  }

  const double minPerpDist = 1e-4 * std::max(1.0, std::abs(extrudeHeight));

  for (const auto& piece : pieces)
  {
    const size_t n = piece.baseVertices.size();
    if (n < 3u || piece.vertexNormals.size() != n)
    {
      ++result.skippedCount;
      continue;
    }

    const auto rawPolyN = polygonNewellNormal(piece.baseVertices);
    const double polyNLen = vm::length(rawPolyN);
    if (polyNLen <= EpsZero)
    {
      ++result.skippedCount;
      continue;
    }
    const auto polyN = rawPolyN / polyNLen;

    auto topVertices = std::vector<vm::vec3d>{};
    topVertices.reserve(n);
    double maxPerp = 0.0;
    bool finiteOk = true;
    for (size_t i = 0u; i < n; ++i)
    {
      const auto dir =
        curveExtrudeDirection(params.extrudeOrientation, piece.vertexNormals[i]);
      const auto offset = extrudeHeight * dir;
      const auto topPt = piece.baseVertices[i] + offset;
      if (!vm::is_finite(piece.baseVertices[i]) || !vm::is_finite(topPt))
      {
        finiteOk = false;
        break;
      }
      maxPerp = std::max(maxPerp, std::abs(vm::dot(offset, polyN)));
      topVertices.push_back(topPt);
    }

    if (!finiteOk || maxPerp < minPerpDist)
    {
      ++result.skippedCount;
      continue;
    }

    const auto isPlanarConvexPolygon =
      [](const std::vector<vm::vec3d>& verts, const double planeTol) {
        const size_t vn = verts.size();
        if (vn < 3u)
        {
          return false;
        }
        const auto rawN = polygonNewellNormal(verts);
        const double nLen = vm::length(rawN);
        if (nLen <= EpsZero)
        {
          return false;
        }
        const auto unitN = rawN / nLen;
        for (size_t idx = 1u; idx < vn; ++idx)
        {
          if (std::abs(vm::dot(verts[idx] - verts[0], unitN)) > planeTol)
          {
            return false;
          }
        }
        bool hasStrictTurn = false;
        for (size_t idx = 0u; idx < vn; ++idx)
        {
          const auto e1 = verts[(idx + 1u) % vn] - verts[idx];
          const auto e2 = verts[(idx + 2u) % vn] - verts[(idx + 1u) % vn];
          const double l1 = vm::length(e1);
          const double l2 = vm::length(e2);
          if (l1 <= EpsZero || l2 <= EpsZero)
          {
            continue;
          }
          const double turn = vm::dot(vm::cross(e1, e2), unitN);
          if (turn < -1e-4 * l1 * l2)
          {
            return false;
          }
          if (turn > 1e-4 * l1 * l2)
          {
            hasStrictTurn = true;
          }
        }
        return hasStrictTurn;
      };

    const auto isPlanarConvexQuad = [&](
                                      const vm::vec3d& p0,
                                      const vm::vec3d& p1,
                                      const vm::vec3d& p2,
                                      const vm::vec3d& p3,
                                      const double planeTol) {
      return isPlanarConvexPolygon(std::vector<vm::vec3d>{p0, p1, p2, p3}, planeTol);
    };

    auto minExtentPt = piece.baseVertices[0];
    auto maxExtentPt = piece.baseVertices[0];
    for (size_t i = 0u; i < n; ++i)
    {
      for (size_t axis = 0u; axis < 3u; ++axis)
      {
        minExtentPt[axis] =
          std::min(minExtentPt[axis], std::min(piece.baseVertices[i][axis], topVertices[i][axis]));
        maxExtentPt[axis] =
          std::max(maxExtentPt[axis], std::max(piece.baseVertices[i][axis], topVertices[i][axis]));
      }
    }
    const double pieceMaxExtent = vm::length(maxExtentPt - minExtentPt);
    const double planarityTol = std::min(
      {0.02, 0.05 * std::abs(extrudeHeight), std::max(1e-3, 1e-5 * pieceMaxExtent)});
    const double minPrismTriAlt = std::min(0.25, 0.25 * params.width);
    const double minSliverAlt = std::min(0.25, 0.25 * std::abs(extrudeHeight));
    const double minTetEdge = std::min(0.25, 0.5 * std::abs(extrudeHeight));
    const double minTetVol =
      std::min(0.125, 0.05 * std::abs(extrudeHeight) * minPrismTriAlt * minPrismTriAlt);

    bool canUseSingleHull =
      isPlanarConvexPolygon(piece.baseVertices, planarityTol)
      && isPlanarConvexPolygon(topVertices, planarityTol);
    if (canUseSingleHull)
    {
      for (size_t i = 0u; i < n; ++i)
      {
        const size_t next = (i + 1u) % n;
        if (!isPlanarConvexQuad(
              piece.baseVertices[i],
              piece.baseVertices[next],
              topVertices[next],
              topVertices[i],
              planarityTol))
        {
          canUseSingleHull = false;
          break;
        }
      }
    }

    // Attempt single convex brush hull only when all faces are planar and convex
    if (canUseSingleHull)
    {
      auto hullPts = std::vector<vm::vec3d>{};
      hullPts.reserve(n * 2u);
      for (size_t i = 0u; i < n; ++i)
      {
        hullPts.push_back(piece.baseVertices[i]);
        hullPts.push_back(topVertices[i]);
      }

      if (auto brushRes = builder.createBrush(hullPts, materialName); brushRes.is_success())
      {
        result.brushes.push_back(std::move(brushRes).value());
        continue;
      }
    }

    // Fallback for twisted/non-planar 3D segments: split into triangular prisms / tetrahedra
    const auto isValidPlanarPrism =
      [&](const size_t i0, const size_t i1, const size_t i2) {
        const auto& b0 = piece.baseVertices[i0];
        const auto& b1 = piece.baseVertices[i1];
        const auto& b2 = piece.baseVertices[i2];
        const auto& t0 = topVertices[i0];
        const auto& t1 = topVertices[i1];
        const auto& t2 = topVertices[i2];

        if (
          triangleMinAltitude3D(b0, b1, b2) < minPrismTriAlt
          || triangleMinAltitude3D(t0, t1, t2) < minPrismTriAlt)
        {
          return false;
        }

        const auto baseCross = vm::cross(b1 - b0, b2 - b0);
        const double baseCrossLen = vm::length(baseCross);
        if (baseCrossLen <= EpsZero)
        {
          return false;
        }
        const auto baseN = baseCross / baseCrossLen;
        const double h0 = std::abs(vm::dot(t0 - b0, baseN));
        const double h1 = std::abs(vm::dot(t1 - b0, baseN));
        const double h2 = std::abs(vm::dot(t2 - b0, baseN));
        if (std::min(h0, std::min(h1, h2)) < minSliverAlt)
        {
          return false;
        }

        return isPlanarConvexQuad(b0, b1, t1, t0, planarityTol)
               && isPlanarConvexQuad(b1, b2, t2, t1, planarityTol)
               && isPlanarConvexQuad(b2, b0, t0, t2, planarityTol);
      };

    size_t subBuilt = 0u;
    const auto emitTrianglePrismOrTets =
      [&](const size_t i0, const size_t i1, const size_t i2) {
        const auto& b0 = piece.baseVertices[i0];
        const auto& b1 = piece.baseVertices[i1];
        const auto& b2 = piece.baseVertices[i2];
        const auto& t0 = topVertices[i0];
        const auto& t1 = topVertices[i1];
        const auto& t2 = topVertices[i2];

        if (isValidPlanarPrism(i0, i1, i2))
        {
          const auto prismPts = std::vector<vm::vec3d>{b0, b1, b2, t0, t1, t2};
          if (auto prismRes = builder.createBrush(prismPts, materialName);
              prismRes.is_success())
          {
            result.brushes.push_back(std::move(prismRes).value());
            ++subBuilt;
            return;
          }
        }

        const auto tryTet = [&](
                              const vm::vec3d& p0,
                              const vm::vec3d& p1,
                              const vm::vec3d& p2,
                              const vm::vec3d& p3) {
          const double vol = tetrahedronVolume(p0, p1, p2, p3);
          const double maxFaceArea = std::max(
            std::max(triangleArea3D(p0, p1, p2), triangleArea3D(p0, p1, p3)),
            std::max(triangleArea3D(p0, p2, p3), triangleArea3D(p1, p2, p3)));
          const double minAlt = (maxFaceArea > 1e-9) ? (3.0 * vol / maxFaceArea) : 0.0;
          const double minEdgeLen = std::min(
            std::min(vm::distance(p0, p1), vm::distance(p0, p2)),
            std::min(
              std::min(vm::distance(p0, p3), vm::distance(p1, p2)),
              std::min(vm::distance(p1, p3), vm::distance(p2, p3))));
          if (vol < minTetVol || minAlt < minSliverAlt || minEdgeLen < minTetEdge)
          {
            return;
          }
          const auto tetPts = std::vector<vm::vec3d>{p0, p1, p2, p3};
          if (auto tetRes = builder.createBrush(tetPts, materialName);
              tetRes.is_success())
          {
            result.brushes.push_back(std::move(tetRes).value());
            ++subBuilt;
          }
        };

        tryTet(b0, b1, b2, t0);
        tryTet(b1, b2, t0, t1);
        tryTet(b2, t0, t1, t2);
      };

    if (n == 4u)
    {
      const auto scoreDiagonal =
        [&](const size_t a0, const size_t a1, const size_t a2,
            const size_t b0, const size_t b1, const size_t b2) {
          const size_t validPrisms = (isValidPlanarPrism(a0, a1, a2) ? 1u : 0u)
                                     + (isValidPlanarPrism(b0, b1, b2) ? 1u : 0u);
          const double minAltA = std::min(
            triangleMinAltitude3D(
              piece.baseVertices[a0], piece.baseVertices[a1], piece.baseVertices[a2]),
            triangleMinAltitude3D(topVertices[a0], topVertices[a1], topVertices[a2]));
          const double minAltB = std::min(
            triangleMinAltitude3D(
              piece.baseVertices[b0], piece.baseVertices[b1], piece.baseVertices[b2]),
            triangleMinAltitude3D(topVertices[b0], topVertices[b1], topVertices[b2]));
          return std::pair<size_t, double>{validPrisms, std::min(minAltA, minAltB)};
        };

      const auto score02 = scoreDiagonal(0u, 1u, 2u, 0u, 2u, 3u);
      const auto score13 = scoreDiagonal(1u, 2u, 3u, 1u, 3u, 0u);
      if (
        score13.first > score02.first
        || (score13.first == score02.first && score13.second > score02.second))
      {
        emitTrianglePrismOrTets(1u, 2u, 3u);
        emitTrianglePrismOrTets(1u, 3u, 0u);
      }
      else
      {
        emitTrianglePrismOrTets(0u, 1u, 2u);
        emitTrianglePrismOrTets(0u, 2u, 3u);
      }
    }
    else
    {
      for (size_t j = 1u; j + 1u < n; ++j)
      {
        emitTrianglePrismOrTets(0u, j, j + 1u);
      }
    }

    if (subBuilt == 0u)
    {
      ++result.skippedCount;
    }
  }

  return result;
}

CurveSurfaceBrushBuildResult buildSurfaceTrackedCurveBrushes(
  const std::vector<vm::vec3d>& points,
  const std::vector<vm::vec3d>& pointNormals,
  const bool closed,
  const CurveShapeParameters& params,
  const double extrudeHeight,
  const mdl::BrushBuilder& builder,
  const std::string& materialName)
{
  const auto pieces =
    buildSurfaceTrackedCurveRibbon(points, pointNormals, closed, params);
  return buildSurfaceTrackedCurveBrushes(
    pieces, params, extrudeHeight, builder, materialName);
}

} // namespace tb::ui

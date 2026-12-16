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

#include "mdl/EdgeSweep.h"

#include "base/Error.h"
#include "mdl/Polyhedron3.h"

#include "vm/constants.h"
#include "vm/plane.h"
#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <unordered_set>
#include <utility>
#include <variant>

namespace tb::mdl
{
namespace
{

constexpr double Quarter = vm::Cd::half_pi();
constexpr double EdgeLenEps = 1e-6;
constexpr double AreaEps = 1e-6;
constexpr double ParallelEps = 1e-6;
constexpr double PivotEps = 1e-6;
constexpr double DupPointEpsSq = 1e-12;
constexpr double StationMatchEps = 1e-6;
constexpr double CoplanarEps = 1e-4;
constexpr double MinFrameExtent = 0.5;

bool isFiniteVec(const vm::vec3d& v)
{
  return std::isfinite(v.x()) && std::isfinite(v.y()) && std::isfinite(v.z());
}

double snapCoord(const double v, const double gridSize)
{
  const double snapped = std::round(v / gridSize) * gridSize;
  return snapped == 0.0 ? 0.0 : snapped;
}

vm::vec3d snapPoint(const vm::vec3d& p, const double gridSize)
{
  if (gridSize <= 0.0)
  {
    return p;
  }
  return vm::vec3d{
    snapCoord(p.x(), gridSize),
    snapCoord(p.y(), gridSize),
    snapCoord(p.z(), gridSize),
  };
}

int sliceCount(const double theta, const int steps)
{
  return std::max(
    1,
    static_cast<int>(
      std::ceil(static_cast<double>(steps) * theta / Quarter - 1e-9)));
}

double polygonArea(const std::vector<vm::vec3d>& poly, const vm::vec3d& normal)
{
  if (poly.size() < 3u)
  {
    return 0.0;
  }
  const vm::vec3d& origin = poly.front();
  double doubleArea = 0.0;
  for (size_t i = 1u; i + 1u < poly.size(); ++i)
  {
    doubleArea += vm::dot(vm::cross(poly[i] - origin, poly[i + 1u] - origin), normal);
  }
  return 0.5 * std::abs(doubleArea);
}

std::pair<double, vm::vec3d> computeAreaAndCentroid(
  const std::vector<vm::vec3d>& poly, const vm::vec3d& normal)
{
  vm::vec3d avg{0.0, 0.0, 0.0};
  for (const auto& p : poly)
  {
    avg = avg + p;
  }
  avg = avg / static_cast<double>(poly.size());

  double sumDoubleArea = 0.0;
  vm::vec3d weightedSum{0.0, 0.0, 0.0};
  const size_t m = poly.size();
  for (size_t i = 0u; i < m; ++i)
  {
    const vm::vec3d a = poly[i] - avg;
    const vm::vec3d b = poly[(i + 1u) % m] - avg;
    const double doubleArea = vm::dot(vm::cross(a, b), normal);
    sumDoubleArea += doubleArea;
    weightedSum = weightedSum + (a + b) * (doubleArea / 3.0);
  }

  const double area = 0.5 * std::abs(sumDoubleArea);
  const vm::vec3d centroid =
    std::abs(sumDoubleArea) > 1e-9 ? (avg + weightedSum / sumDoubleArea) : avg;
  return {area, centroid};
}

struct ValidatedInput
{
  vm::vec3d normal;
  vm::vec3d centroid;
  size_t grabbedEdge = 0u;
  vm::vec3d s0;
  vm::vec3d s1;
  vm::vec3d e;
  vm::vec3d a;
};

Result<ValidatedInput> validateInput(const EdgeSweepInput& input)
{
  const size_t m = input.face.size();
  if (m < 3u)
  {
    return Error{"Face must have at least three points"};
  }

  for (const auto& p : input.face)
  {
    if (!isFiniteVec(p))
    {
      return Error{"Face contains non-finite coordinates"};
    }
  }

  if (!isFiniteVec(input.normal) || vm::is_zero(input.normal, 1e-9))
  {
    return Error{"Face normal is invalid"};
  }
  const vm::vec3d normal = vm::normalize(input.normal);

  for (size_t i = 0u; i < m; ++i)
  {
    if (vm::distance(input.face[i], input.face[(i + 1u) % m]) < EdgeLenEps)
    {
      return Error{"Face contains a zero-length edge"};
    }
  }

  const auto [area, centroid] = computeAreaAndCentroid(input.face, normal);
  if (area < AreaEps)
  {
    return Error{"Face has zero area"};
  }

  if (input.edges.empty())
  {
    return Error{"No edges selected"};
  }

  std::unordered_set<size_t> seen;
  seen.reserve(input.edges.size());
  for (const size_t idx : input.edges)
  {
    if (idx >= m)
    {
      return Error{"Edge index out of range"};
    }
    if (!seen.insert(idx).second)
    {
      return Error{"Duplicate edge index"};
    }
  }

  if (input.grabbedEdge >= m)
  {
    return Error{"Grabbed edge index out of range"};
  }

  const size_t grabbedIdx =
    seen.contains(input.grabbedEdge) ? input.grabbedEdge : input.edges.front();
  const vm::vec3d s0 = input.face[grabbedIdx];
  const vm::vec3d s1 = input.face[(grabbedIdx + 1u) % m];
  const vm::vec3d e = vm::normalize(s1 - s0);
  const vm::vec3d aRaw = vm::cross(normal, e);
  if (vm::is_zero(aRaw, 1e-9))
  {
    return Error{"Selected edge is parallel to face normal"};
  }
  vm::vec3d a = vm::normalize(aRaw);
  if (vm::dot(a, centroid - s0) < 0.0)
  {
    a = -a;
  }

  return ValidatedInput{normal, centroid, grabbedIdx, s0, s1, e, a};
}

struct HalfwayLine
{
  vm::vec3d point;
  vm::vec3d dir;
  vm::vec3d w1; // perpendicular to B in face plane, pointing into part 1
  vm::vec3d w2; // -w1, pointing into part 2
};

Result<HalfwayLine> computeHalfwayLine(
  const std::vector<vm::vec3d>& face,
  const vm::vec3d& normal,
  const size_t idx1,
  const size_t idx2)
{
  const size_t m = face.size();
  const vm::vec3d a0 = face[idx1];
  const vm::vec3d a1 = face[(idx1 + 1u) % m];
  const vm::vec3d b0 = face[idx2];
  const vm::vec3d b1 = face[(idx2 + 1u) % m];

  const vm::vec3d m1 = (a0 + a1) * 0.5;
  const vm::vec3d m2 = (b0 + b1) * 0.5;
  const vm::vec3d e1 = vm::normalize(a1 - a0);
  const vm::vec3d e2 = vm::normalize(b1 - b0);

  vm::vec3d linePoint;
  vm::vec3d lineDir;

  if (vm::length(vm::cross(e1, e2)) < ParallelEps)
  {
    lineDir = e1;
    linePoint = (m1 + m2) * 0.5;
  }
  else
  {
    const vm::vec3d vRaw = vm::cross(normal, e1);
    if (vm::is_zero(vRaw, 1e-9))
    {
      return Error{"The halfway line does not cross the face"};
    }
    const vm::vec3d vAxis = vm::normalize(vRaw);
    const double dy = vm::dot(b0 - a0, vAxis);
    const double ey = vm::dot(e2, vAxis);
    if (std::abs(ey) < 1e-9)
    {
      return Error{"The halfway line does not cross the face"};
    }
    const double s = -dy / ey;
    const vm::vec3d k = b0 + e2 * s;
    if (vm::is_zero(m1 - k, 1e-9) || vm::is_zero(m2 - k, 1e-9))
    {
      return Error{"The halfway line does not cross the face"};
    }
    const vm::vec3d d1 = vm::normalize(m1 - k);
    const vm::vec3d d2 = vm::normalize(m2 - k);
    const vm::vec3d bisSum = d1 + d2;
    if (vm::is_zero(bisSum, 1e-9))
    {
      return Error{"The halfway line does not cross the face"};
    }
    linePoint = k;
    lineDir = vm::normalize(bisSum);
  }

  const vm::vec3d wRaw = vm::cross(normal, lineDir);
  if (vm::is_zero(wRaw, 1e-9))
  {
    return Error{"The halfway line does not cross the face"};
  }
  vm::vec3d w1 = vm::normalize(wRaw);
  if (vm::dot(m1 - linePoint, w1) < 0.0)
  {
    w1 = -w1;
  }
  return HalfwayLine{linePoint, lineDir, w1, -w1};
}

std::vector<vm::vec3d> clipConvexPolygonHalfPlane(
  const std::vector<vm::vec3d>& poly,
  const vm::vec3d& linePoint,
  const vm::vec3d& inwardNormal)
{
  constexpr double OnLineEps = 1e-7;
  std::vector<vm::vec3d> out;
  const size_t n = poly.size();
  if (n < 3u)
  {
    return out;
  }
  out.reserve(n + 1u);

  for (size_t i = 0u; i < n; ++i)
  {
    const vm::vec3d& cur = poly[i];
    const vm::vec3d& next = poly[(i + 1u) % n];
    const double dCur = vm::dot(cur - linePoint, inwardNormal);
    const double dNext = vm::dot(next - linePoint, inwardNormal);

    if (dCur >= -OnLineEps)
    {
      out.push_back(cur);
    }
    if ((dCur > OnLineEps && dNext < -OnLineEps) || (dCur < -OnLineEps && dNext > OnLineEps))
    {
      const double t = dCur / (dCur - dNext);
      out.push_back(cur + (next - cur) * t);
    }
  }

  std::vector<vm::vec3d> cleaned;
  cleaned.reserve(out.size());
  for (const auto& pt : out)
  {
    if (cleaned.empty() || !vm::is_equal(cleaned.back(), pt, 1e-6))
    {
      cleaned.push_back(pt);
    }
  }
  if (cleaned.size() >= 2u && vm::is_equal(cleaned.front(), cleaned.back(), 1e-6))
  {
    cleaned.pop_back();
  }
  return cleaned;
}

bool stationsEqual(
  const std::vector<vm::vec3d>& lhs, const std::vector<vm::vec3d>& rhs)
{
  if (lhs.size() != rhs.size())
  {
    return false;
  }
  for (size_t i = 0u; i < lhs.size(); ++i)
  {
    if (!vm::is_equal(lhs[i], rhs[i], StationMatchEps))
    {
      return false;
    }
  }
  return true;
}

std::vector<vm::vec3d> deduplicatePoints(const std::vector<vm::vec3d>& raw)
{
  std::vector<vm::vec3d> unique;
  unique.reserve(raw.size());
  for (const auto& p : raw)
  {
    const bool dup = std::ranges::any_of(unique, [&](const auto& q) {
      return vm::squared_distance(p, q) <= DupPointEpsSq;
    });
    if (!dup)
    {
      unique.push_back(p);
    }
  }
  return unique;
}

bool isCoplanar(const std::vector<vm::vec3d>& pts)
{
  if (pts.size() < 4u)
  {
    return true;
  }

  const vm::vec3d& p0 = pts.front();
  size_t i1 = 0u;
  double maxDistSq = 0.0;
  for (size_t i = 1u; i < pts.size(); ++i)
  {
    const double dSq = vm::squared_distance(pts[i], p0);
    if (dSq > maxDistSq)
    {
      maxDistSq = dSq;
      i1 = i;
    }
  }
  if (maxDistSq <= 1e-12)
  {
    return true;
  }

  const vm::vec3d d1 = pts[i1] - p0;
  vm::vec3d bestCross{0.0, 0.0, 0.0};
  double maxCrossSq = 0.0;
  for (size_t i = 1u; i < pts.size(); ++i)
  {
    if (i == i1)
    {
      continue;
    }
    const vm::vec3d c = vm::cross(d1, pts[i] - p0);
    const double cSq = vm::squared_length(c);
    if (cSq > maxCrossSq)
    {
      maxCrossSq = cSq;
      bestCross = c;
    }
  }
  if (maxCrossSq <= 1e-18)
  {
    return true;
  }

  const vm::vec3d planeN = vm::normalize(bestCross);
  double maxPlaneDist = 0.0;
  for (const auto& p : pts)
  {
    maxPlaneDist = std::max(maxPlaneDist, std::abs(vm::dot(p - p0, planeN)));
  }
  return maxPlaneDist <= CoplanarEps;
}

bool isTooThinInFrame(
  const std::vector<vm::vec3d>& pts,
  const vm::vec3d& eAxis,
  const vm::vec3d& aAxis,
  const vm::vec3d& nAxis)
{
  double minE = std::numeric_limits<double>::max();
  double maxE = std::numeric_limits<double>::lowest();
  double minA = std::numeric_limits<double>::max();
  double maxA = std::numeric_limits<double>::lowest();
  double minN = std::numeric_limits<double>::max();
  double maxN = std::numeric_limits<double>::lowest();

  for (const auto& p : pts)
  {
    const double pe = vm::dot(p, eAxis);
    const double pa = vm::dot(p, aAxis);
    const double pn = vm::dot(p, nAxis);
    minE = std::min(minE, pe);
    maxE = std::max(maxE, pe);
    minA = std::min(minA, pa);
    maxA = std::max(maxA, pa);
    minN = std::min(minN, pn);
    maxN = std::max(maxN, pn);
  }

  const double minExtent = std::min({maxE - minE, maxA - minA, maxN - minN});
  return minExtent < MinFrameExtent;
}

void addCandidateBrush(
  const std::vector<vm::vec3d>& rawPts,
  const vm::vec3d& eAxis,
  const vm::vec3d& aAxis,
  const vm::vec3d& nAxis,
  EdgeSweepResult& result)
{
  auto pts = deduplicatePoints(rawPts);
  if (pts.size() < 4u || isTooThinInFrame(pts, eAxis, aAxis, nAxis) || isCoplanar(pts))
  {
    ++result.dropped;
    return;
  }
  result.brushes.push_back(std::move(pts));
}

double faceExtentAcross(
  const std::vector<vm::vec3d>& face, const vm::vec3d& s0, const vm::vec3d& a)
{
  double maxU = 0.0;
  for (const auto& p : face)
  {
    maxU = std::max(maxU, vm::dot(p - s0, a));
  }
  return maxU;
}

bool canUseSingleBendBrush(
  const std::vector<vm::vec3d>& face,
  const vm::vec3d& s0,
  const vm::vec3d& e,
  const vm::vec3d& a,
  const double w,
  const double innerRadius)
{
  if (innerRadius > 1e-9)
  {
    return false;
  }

  const size_t m = face.size();
  for (size_t k = 0u; k < m; ++k)
  {
    const double u0 = vm::dot(face[k] - s0, a);
    const double u1 = vm::dot(face[(k + 1u) % m] - s0, a);
    if (u0 >= w - PivotEps && u1 >= w - PivotEps)
    {
      const double v0 = vm::dot(face[k] - s0, e);
      const double v1 = vm::dot(face[(k + 1u) % m] - s0, e);
      const double vMin = std::min(v0, v1);
      const double vMax = std::max(v0, v1);

      bool allInside = true;
      for (const auto& p : face)
      {
        const double vp = vm::dot(p - s0, e);
        if (vp < vMin - PivotEps || vp > vMax + PivotEps)
        {
          allInside = false;
          break;
        }
      }
      if (allInside)
      {
        return true;
      }
    }
  }
  return false;
}

struct BendStation
{
  std::vector<vm::vec3d> pts;
  vm::vec2d aEnd;      // (across, height) of inner extreme row (rhoMin)
  vm::vec2d bEnd;      // (across, height) of outer extreme row (rhoMax)
  vm::vec2d fwdNormal; // unit forward normal in (a, n) pointing in increasing phi
};

std::optional<vm::vec2d> stationForwardNormal(const vm::vec2d& aEnd, const vm::vec2d& bEnd)
{
  const vm::vec2d seg = bEnd - aEnd;
  const double len = vm::length(seg);
  if (len < MinFrameExtent)
  {
    return std::nullopt;
  }
  return vm::vec2d{seg.y() / len, -seg.x() / len};
}

bool stationsSeparatePair(const BendStation& earlier, const BendStation& later)
{
  constexpr double SepEps = 1e-6;
  const double fA = vm::dot(later.aEnd - earlier.aEnd, earlier.fwdNormal);
  const double fB = vm::dot(later.bEnd - earlier.aEnd, earlier.fwdNormal);
  const double bA = vm::dot(earlier.aEnd - later.aEnd, later.fwdNormal);
  const double bB = vm::dot(earlier.bEnd - later.aEnd, later.fwdNormal);
  return fA >= -SepEps && fB >= -SepEps && bA <= SepEps && bB <= SepEps;
}

bool stationAdvancesCleanly(
  const BendStation& prev, const BendStation& cand, const double gridSize)
{
  const double fA = vm::dot(cand.aEnd - prev.aEnd, prev.fwdNormal);
  const double fB = vm::dot(cand.bEnd - prev.aEnd, prev.fwdNormal);
  if (std::max(fA, fB) < MinFrameExtent)
  {
    return false;
  }
  if (gridSize > 0.0 && prev.pts.size() == cand.pts.size())
  {
    for (size_t k = 0u; k < prev.pts.size(); ++k)
    {
      const double d = vm::distance(prev.pts[k], cand.pts[k]);
      if (d > 1e-6 && d < MinFrameExtent)
      {
        return false;
      }
    }
  }
  return true;
}

Result<EdgeSweepResult> buildBend(
  const EdgeSweepInput& input,
  const ValidatedInput& v,
  const EdgeSweepParams& params,
  const int steps)
{
  EdgeSweepResult result;
  result.kind = EdgeSweepKind::Bend;

  const double w = faceExtentAcross(input.face, v.s0, v.a);
  if (w < EdgeLenEps)
  {
    return Error{"Face has zero extent across selected edge"};
  }

  const double across = std::max(0.0, params.across);
  const double r = std::max(0.0, params.lift);
  const double outerR = w + r;

  result.innerRadius = r;

  const double thetaDrag =
    across <= 1e-9
      ? 0.0
      : (across <= outerR ? std::acos(std::clamp(1.0 - across / outerR, 0.0, 1.0)) : Quarter);
  const double theta = std::clamp(
    thetaDrag + params.rollAngle
      + static_cast<double>(params.rollNotches) * Quarter / static_cast<double>(steps),
    0.0,
    Quarter);

  if (theta <= 1e-9)
  {
    result.angle = 0.0;
    result.straight = 0.0;
    return result;
  }

  const double straightLen =
    theta >= Quarter - 1e-6 ? std::max(0.0, across - outerR) : 0.0;

  result.angle = theta;
  result.straight = 0.0;

  double rhoMin = std::numeric_limits<double>::max();
  double rhoMax = std::numeric_limits<double>::lowest();
  double eMin = std::numeric_limits<double>::max();
  double eMax = std::numeric_limits<double>::lowest();
  std::vector<double> distinctRhos;
  std::vector<double> vertexRhos;
  std::vector<double> vertexEs;
  vertexRhos.reserve(input.face.size());
  vertexEs.reserve(input.face.size());

  for (const auto& p : input.face)
  {
    const double u = vm::dot(p - v.s0, v.a);
    const double rho = outerR - u;
    const double pe = vm::dot(p - v.s0, v.e);
    vertexRhos.push_back(rho);
    vertexEs.push_back(pe);
    rhoMin = std::min(rhoMin, rho);
    rhoMax = std::max(rhoMax, rho);
    eMin = std::min(eMin, pe);
    eMax = std::max(eMax, pe);
    const bool seenRho = std::ranges::any_of(
      distinctRhos, [&](const double existing) { return std::abs(existing - rho) <= 1e-5; });
    if (!seenRho)
    {
      distinctRhos.push_back(rho);
    }
  }

  const double rhoSpan = rhoMax - rhoMin;
  const vm::vec3d refOrigin = v.s0 + v.e * (0.5 * (eMin + eMax));
  const bool preferPerPointSnap = (params.gridSize <= 0.0) || (distinctRhos.size() <= 2u);
  const bool singleBrush = canUseSingleBendBrush(input.face, v.s0, v.e, v.a, w, r);

  const auto buildPlanarStationPts = [&](const vm::vec2d& aEnd, const vm::vec2d& bEnd) {
    std::vector<vm::vec3d> pts;
    pts.reserve(input.face.size());
    for (size_t k = 0u; k < input.face.size(); ++k)
    {
      const double t = rhoSpan > EdgeLenEps ? (vertexRhos[k] - rhoMin) / rhoSpan : 0.0;
      const vm::vec2d an = aEnd * (1.0 - t) + bEnd * t;
      pts.push_back(v.s0 + v.e * vertexEs[k] + v.a * an.x() + v.normal * an.y());
    }
    return pts;
  };

  const auto makeBendStationAt =
    [&](const double phi, const BendStation& prev) -> std::optional<BendStation> {
    const double cosPhi = std::cos(phi);
    const double sinPhi = std::sin(phi);
    const vm::vec2d expectedFwd{sinPhi, cosPhi};

    if (preferPerPointSnap)
    {
      std::vector<vm::vec3d> pts;
      pts.reserve(input.face.size());
      vm::vec2d sumA{0.0, 0.0};
      size_t countA = 0u;
      vm::vec2d sumB{0.0, 0.0};
      size_t countB = 0u;

      for (size_t k = 0u; k < input.face.size(); ++k)
      {
        const auto& p = input.face[k];
        const double rho = vertexRhos[k];
        const vm::vec3d turned =
          p + v.a * (rho - rho * cosPhi) + v.normal * (rho * sinPhi);
        const vm::vec3d sp =
          (params.gridSize > 0.0 && rho <= PivotEps) ? p : snapPoint(turned, params.gridSize);
        pts.push_back(sp);

        const vm::vec2d an{vm::dot(sp - v.s0, v.a), vm::dot(sp - v.s0, v.normal)};
        if (std::abs(rho - rhoMin) <= 1e-5)
        {
          sumA = sumA + an;
          ++countA;
        }
        else if (std::abs(rho - rhoMax) <= 1e-5)
        {
          sumB = sumB + an;
          ++countB;
        }
      }

      if (countA > 0u && countB > 0u)
      {
        const vm::vec2d aEnd = sumA / static_cast<double>(countA);
        const vm::vec2d bEnd = sumB / static_cast<double>(countB);
        if (const auto fwd = stationForwardNormal(aEnd, bEnd))
        {
          if (vm::dot(*fwd, expectedFwd) > 1e-3)
          {
            bool planar = true;
            for (const auto& sp : pts)
            {
              const vm::vec2d an{vm::dot(sp - v.s0, v.a), vm::dot(sp - v.s0, v.normal)};
              if (std::abs(vm::dot(an - aEnd, *fwd)) > 1e-5)
              {
                planar = false;
                break;
              }
            }
            if (planar)
            {
              return BendStation{std::move(pts), aEnd, bEnd, *fwd};
            }
          }
        }
      }
    }

    // Snap the two extreme rows (nearest and farthest from the pivot) and place every
    // other vertex of the station on the plane through them.
    const vm::vec3d qMin =
      refOrigin + v.a * (outerR - rhoMin * cosPhi) + v.normal * (rhoMin * sinPhi);
    const vm::vec3d qMax =
      refOrigin + v.a * (outerR - rhoMax * cosPhi) + v.normal * (rhoMax * sinPhi);
    const vm::vec3d sMin =
      rhoMin <= PivotEps ? qMin : snapPoint(qMin, params.gridSize);
    const vm::vec3d sMax = snapPoint(qMax, params.gridSize);

    vm::vec2d aEnd{vm::dot(sMin - v.s0, v.a), vm::dot(sMin - v.s0, v.normal)};
    vm::vec2d bEnd{vm::dot(sMax - v.s0, v.a), vm::dot(sMax - v.s0, v.normal)};

    // At a quarter turn the station must stand square (both extreme rows at one across
    // coordinate) so a subsequent straight piece cannot become a sliver wedge.
    if (params.gridSize > 0.0 && std::abs(phi - Quarter) <= 1e-6)
    {
      if (rhoMin <= PivotEps)
      {
        bEnd = vm::vec2d{aEnd.x(), bEnd.y()};
      }
      else
      {
        aEnd = vm::vec2d{bEnd.x(), aEnd.y()};
      }
    }

    if (params.gridSize > 0.0 && !singleBrush)
    {
      if (vm::distance(aEnd, prev.aEnd) < MinFrameExtent)
      {
        aEnd = prev.aEnd;
      }
      if (vm::distance(bEnd, prev.bEnd) < MinFrameExtent)
      {
        bEnd = prev.bEnd;
      }

      // Keep the inner extreme row's step parallel to the outer row's step so every
      // diagonal side quad stays planar instead of splitting into twisted triangles.
      const vm::vec2d db = bEnd - prev.bEnd;
      const vm::vec2d da = aEnd - prev.aEnd;
      if (vm::length(db) > 1e-6 && vm::length(da) > 1e-6)
      {
        const vm::vec2d dbDir = vm::normalize(db);
        double proj = std::max(0.0, vm::dot(da, dbDir));
        if (proj < MinFrameExtent)
        {
          proj = 0.0;
        }
        aEnd = prev.aEnd + dbDir * proj;
      }
    }

    const auto fwd = stationForwardNormal(aEnd, bEnd);
    if (!fwd || vm::dot(*fwd, expectedFwd) <= 1e-3)
    {
      return std::nullopt;
    }

    return BendStation{buildPlanarStationPts(aEnd, bEnd), aEnd, bEnd, *fwd};
  };

  const int nSlices = sliceCount(theta, steps);
  std::vector<BendStation> stations;
  stations.reserve(static_cast<size_t>(nSlices) + 1u);

  // Station 0 is the face itself, unsnapped.
  stations.push_back(BendStation{
    input.face,
    vm::vec2d{outerR - rhoMin, 0.0},
    vm::vec2d{outerR - rhoMax, 0.0},
    vm::vec2d{0.0, 1.0},
  });

  const auto separatesPrefix = [&](const size_t count, const BendStation& cand) {
    for (size_t idx = 0u; idx < count; ++idx)
    {
      if (!stationsSeparatePair(stations[idx], cand))
      {
        return false;
      }
    }
    return true;
  };
  const auto separatesAll = [&](const BendStation& cand) {
    return separatesPrefix(stations.size(), cand);
  };

  for (int j = 1; j <= nSlices; ++j)
  {
    const double phi = theta * static_cast<double>(j) / static_cast<double>(nSlices);
    auto cand = makeBendStationAt(phi, stations.back());
    if (!cand)
    {
      ++result.dropped;
      continue;
    }
    if (stationsEqual(stations.back().pts, cand->pts))
    {
      continue;
    }

    if (singleBrush || params.gridSize <= 0.0)
    {
      stations.push_back(std::move(*cand));
      continue;
    }

    if (separatesAll(*cand))
    {
      if (stationAdvancesCleanly(stations.back(), *cand, params.gridSize))
      {
        stations.push_back(std::move(*cand));
      }
      else
      {
        ++result.dropped;
      }
    }
    else if (j == nSlices)
    {
      // Ensure the final station is not blocked by an intermediate snapped station that
      // jumped past it on a coarse grid, without discarding valid slices if cand fails
      // against station 0 itself.
      size_t keep = stations.size();
      while (keep > 1u && !separatesPrefix(keep, *cand))
      {
        --keep;
      }
      if (
        separatesPrefix(keep, *cand)
        && stationAdvancesCleanly(stations[keep - 1u], *cand, params.gridSize))
      {
        result.dropped += stations.size() - keep;
        stations.resize(keep);
        stations.push_back(std::move(*cand));
      }
      else
      {
        ++result.dropped;
      }
    }
    else
    {
      ++result.dropped;
    }
  }

  // Straight extension: move the last station by a * straightLen and snap it the same
  // way stations are snapped. Omit if snapping collapses it to zero; report built length.
  std::optional<BendStation> straightStation;
  if (straightLen > 1e-9 && !stations.empty())
  {
    const auto& last = stations.back();
    const vm::vec3d shift = v.a * straightLen;
    std::optional<BendStation> cand;

    if (preferPerPointSnap)
    {
      std::vector<vm::vec3d> pts;
      pts.reserve(last.pts.size());
      vm::vec2d sumA{0.0, 0.0};
      size_t countA = 0u;
      vm::vec2d sumB{0.0, 0.0};
      size_t countB = 0u;

      for (size_t k = 0u; k < last.pts.size(); ++k)
      {
        const vm::vec3d sp = snapPoint(last.pts[k] + shift, params.gridSize);
        pts.push_back(sp);
        const vm::vec2d an{vm::dot(sp - v.s0, v.a), vm::dot(sp - v.s0, v.normal)};
        if (std::abs(vertexRhos[k] - rhoMin) <= 1e-5)
        {
          sumA = sumA + an;
          ++countA;
        }
        else if (std::abs(vertexRhos[k] - rhoMax) <= 1e-5)
        {
          sumB = sumB + an;
          ++countB;
        }
      }

      if (countA > 0u && countB > 0u)
      {
        const vm::vec2d aEnd = sumA / static_cast<double>(countA);
        const vm::vec2d bEnd = sumB / static_cast<double>(countB);
        if (const auto fwd = stationForwardNormal(aEnd, bEnd))
        {
          bool planar = true;
          for (const auto& sp : pts)
          {
            const vm::vec2d an{vm::dot(sp - v.s0, v.a), vm::dot(sp - v.s0, v.normal)};
            if (std::abs(vm::dot(an - aEnd, *fwd)) > 1e-5)
            {
              planar = false;
              break;
            }
          }
          if (planar && vm::dot(*fwd, vm::vec2d{1.0, 0.0}) > 1e-3)
          {
            cand = BendStation{std::move(pts), aEnd, bEnd, *fwd};
          }
        }
      }
    }

    if (!cand)
    {
      const vm::vec3d qMinS =
        refOrigin + v.a * (last.aEnd.x() + straightLen) + v.normal * last.aEnd.y();
      const vm::vec3d qMaxS =
        refOrigin + v.a * (last.bEnd.x() + straightLen) + v.normal * last.bEnd.y();
      const vm::vec3d sMinS = snapPoint(qMinS, params.gridSize);
      const vm::vec3d sMaxS = snapPoint(qMaxS, params.gridSize);

      vm::vec2d aEndS{vm::dot(sMinS - v.s0, v.a), vm::dot(sMinS - v.s0, v.normal)};
      vm::vec2d bEndS{vm::dot(sMaxS - v.s0, v.a), vm::dot(sMaxS - v.s0, v.normal)};
      if (params.gridSize > 0.0)
      {
        if (vm::distance(aEndS, last.aEnd) < MinFrameExtent)
        {
          aEndS = last.aEnd;
        }
        if (vm::distance(bEndS, last.bEnd) < MinFrameExtent)
        {
          bEndS = last.bEnd;
        }

        if (!singleBrush)
        {
          const vm::vec2d db = bEndS - last.bEnd;
          const vm::vec2d da = aEndS - last.aEnd;
          if (vm::length(db) > 1e-6 && vm::length(da) > 1e-6)
          {
            const vm::vec2d dbDir = vm::normalize(db);
            double proj = std::max(0.0, vm::dot(da, dbDir));
            if (proj < MinFrameExtent)
            {
              proj = 0.0;
            }
            aEndS = last.aEnd + dbDir * proj;
          }
        }
      }
      if (const auto fwd = stationForwardNormal(aEndS, bEndS))
      {
        if (vm::dot(*fwd, vm::vec2d{1.0, 0.0}) > 1e-3)
        {
          cand = BendStation{buildPlanarStationPts(aEndS, bEndS), aEndS, bEndS, *fwd};
        }
      }
    }

    if (cand && !stationsEqual(last.pts, cand->pts))
    {
      const double advA = cand->aEnd.x() - last.aEnd.x();
      const double advB = cand->bEnd.x() - last.bEnd.x();
      const double builtLen = 0.5 * (advA + advB);
      const double minStraight = params.gridSize > 0.0 ? MinFrameExtent : 1e-9;
      const bool validStraight =
        std::min(advA, advB) >= minStraight
        && (singleBrush || params.gridSize <= 0.0
            || (separatesAll(*cand)
                && stationAdvancesCleanly(last, *cand, params.gridSize)));
      if (validStraight)
      {
        result.straight = builtLen;
        straightStation = std::move(*cand);
      }
    }
  }

  if (singleBrush)
  {
    std::vector<vm::vec3d> allPts;
    allPts.reserve(
      (stations.size() + (straightStation ? 1u : 0u)) * input.face.size());
    for (const auto& station : stations)
    {
      allPts.insert(allPts.end(), station.pts.begin(), station.pts.end());
    }
    if (straightStation)
    {
      allPts.insert(
        allPts.end(), straightStation->pts.begin(), straightStation->pts.end());
    }
    addCandidateBrush(allPts, v.e, v.a, v.normal, result);
  }
  else
  {
    for (size_t j = 1u; j < stations.size(); ++j)
    {
      std::vector<vm::vec3d> slicePts;
      slicePts.reserve(stations[j - 1u].pts.size() + stations[j].pts.size());
      slicePts.insert(
        slicePts.end(), stations[j - 1u].pts.begin(), stations[j - 1u].pts.end());
      slicePts.insert(slicePts.end(), stations[j].pts.begin(), stations[j].pts.end());
      addCandidateBrush(slicePts, v.e, v.a, v.normal, result);
    }

    if (straightStation)
    {
      std::vector<vm::vec3d> straightPts;
      straightPts.reserve(stations.back().pts.size() + straightStation->pts.size());
      straightPts.insert(
        straightPts.end(), stations.back().pts.begin(), stations.back().pts.end());
      straightPts.insert(
        straightPts.end(), straightStation->pts.begin(), straightStation->pts.end());
      addCandidateBrush(straightPts, v.e, v.a, v.normal, result);
    }
  }

  return result;
}

Result<EdgeSweepResult> buildFold(
  const EdgeSweepInput& input,
  const ValidatedInput& v,
  const EdgeSweepParams& params,
  const int steps)
{
  auto halfwayRes =
    computeHalfwayLine(input.face, v.normal, input.edges[0], input.edges[1]);
  if (halfwayRes.is_error())
  {
    return std::get<Error>(halfwayRes.error());
  }
  const HalfwayLine& b = halfwayRes.value();

  const auto part1 = clipConvexPolygonHalfPlane(input.face, b.point, b.w1);
  const auto part2 = clipConvexPolygonHalfPlane(input.face, b.point, b.w2);
  if (
    part1.size() < 3u || polygonArea(part1, v.normal) < AreaEps || part2.size() < 3u
    || polygonArea(part2, v.normal) < AreaEps)
  {
    return Error{"The halfway line does not cross the face"};
  }

  double rhoMax = 0.0;
  for (const auto& p : part1)
  {
    rhoMax = std::max(rhoMax, vm::dot(p - b.point, b.w1));
  }
  for (const auto& p : part2)
  {
    rhoMax = std::max(rhoMax, vm::dot(p - b.point, b.w2));
  }
  if (rhoMax < EdgeLenEps)
  {
    return Error{"The halfway line does not cross the face"};
  }

  const vm::vec3d grabbedMid = (v.s0 + v.s1) * 0.5;
  const double reach = std::abs(vm::dot(grabbedMid - b.point, b.w1));
  const double across = std::max(0.0, params.across);
  const double lift = std::max(0.0, params.lift);
  const double kh = 1.0 + lift / rhoMax;

  const double thetaDrag =
    reach > 1e-9 ? std::acos(std::clamp(1.0 - across / reach, 0.0, 1.0)) : 0.0;
  const double theta = std::clamp(
    thetaDrag + params.rollAngle
      + static_cast<double>(params.rollNotches) * Quarter / static_cast<double>(steps),
    0.0,
    Quarter);

  EdgeSweepResult result;
  result.kind = EdgeSweepKind::Fold;
  result.angle = theta;
  result.height = kh * rhoMax * std::sin(theta);

  if (theta <= 1e-9)
  {
    result.angle = 0.0;
    result.height = 0.0;
    return result;
  }

  // Outward vertical side planes of the prism over input.face.
  std::vector<vm::plane3d> faceSidePlanes;
  faceSidePlanes.reserve(input.face.size());
  const size_t fm = input.face.size();
  for (size_t i = 0u; i < fm; ++i)
  {
    const vm::vec3d& p0 = input.face[i];
    const vm::vec3d& p1 = input.face[(i + 1u) % fm];
    const vm::vec3d edgeDir = vm::normalize(p1 - p0);
    vm::vec3d outN = vm::cross(edgeDir, v.normal);
    if (vm::is_zero(outN, 1e-9))
    {
      continue;
    }
    outN = vm::normalize(outN);
    if (vm::dot(outN, v.centroid - p0) > 0.0)
    {
      outN = -outN;
    }
    faceSidePlanes.emplace_back(p0, outN);
  }

  const int nSlices = sliceCount(theta, steps);
  const auto buildPart = [&](const std::vector<vm::vec3d>& part, const vm::vec3d& wk) {
    double rhoMaxPart = 0.0;
    double bMin = std::numeric_limits<double>::max();
    double bMax = std::numeric_limits<double>::lowest();
    std::vector<double> distinctRhos;

    for (const auto& p : part)
    {
      const double rho = std::max(0.0, vm::dot(p - b.point, wk));
      rhoMaxPart = std::max(rhoMaxPart, rho);
      const double pb = vm::dot(p - b.point, b.dir);
      bMin = std::min(bMin, pb);
      bMax = std::max(bMax, pb);
      const bool seenRho = std::ranges::any_of(
        distinctRhos, [&](const double existing) { return std::abs(existing - rho) <= 1e-5; });
      if (!seenRho)
      {
        distinctRhos.push_back(rho);
      }
    }

    const vm::vec3d bRef = b.point + b.dir * (0.5 * (bMin + bMax));
    const bool preferPerPointSnap =
      (params.gridSize <= 0.0) || (distinctRhos.size() <= 2u);

    std::vector<vm::vec3d> pts;
    pts.reserve(part.size() * (static_cast<size_t>(nSlices) + 1u));

    // Station 0 is unsnapped.
    for (const auto& p : part)
    {
      pts.push_back(p);
    }

    for (int j = 1; j <= nSlices; ++j)
    {
      const double phi = theta * static_cast<double>(j) / static_cast<double>(nSlices);
      const double cosPhi = std::cos(phi);
      const double cosMinusOne = cosPhi - 1.0;
      const double sinPhi = std::sin(phi);

      bool usedPerPoint = false;
      if (preferPerPointSnap)
      {
        std::vector<vm::vec3d> stationPts;
        stationPts.reserve(part.size());
        vm::vec2d sumFar{0.0, 0.0};
        size_t countFar = 0u;

        for (const auto& p : part)
        {
          const double rho = std::max(0.0, vm::dot(p - b.point, wk));
          if (rho <= PivotEps)
          {
            continue;
          }
          const vm::vec3d turned =
            p + wk * (rho * cosMinusOne) + v.normal * (kh * rho * sinPhi);
          const vm::vec3d sp = snapPoint(turned, params.gridSize);
          stationPts.push_back(sp);
          sumFar = sumFar + vm::vec2d{vm::dot(sp - b.point, wk), vm::dot(sp - b.point, v.normal)};
          ++countFar;
        }

        if (countFar > 0u)
        {
          const vm::vec2d farAvg = sumFar / static_cast<double>(countFar);
          const double farLen = vm::length(farAvg);
          bool planar = farLen > 1e-6;
          if (planar)
          {
            const vm::vec2d planeN{-farAvg.y() / farLen, farAvg.x() / farLen};
            for (const auto& sp : stationPts)
            {
              const vm::vec2d wn{
                vm::dot(sp - b.point, wk), vm::dot(sp - b.point, v.normal)};
              if (std::abs(vm::dot(wn, planeN)) > 1e-5)
              {
                planar = false;
                break;
              }
            }
          }
          if (planar)
          {
            if (params.gridSize <= 0.0 || farAvg.y() >= MinFrameExtent)
            {
              pts.insert(pts.end(), stationPts.begin(), stationPts.end());
            }
            usedPerPoint = true;
          }
        }
      }

      if (!usedPerPoint && rhoMaxPart > EdgeLenEps)
      {
        // Extreme rows are B (rho = 0, fixed) and rhoMaxPart; place every other point
        // on the plane through B and the snapped far extreme row.
        const vm::vec3d qMax =
          bRef + wk * (rhoMaxPart * cosPhi) + v.normal * (kh * rhoMaxPart * sinPhi);
        const vm::vec3d sMax = snapPoint(qMax, params.gridSize);
        const double wMax = std::max(0.0, vm::dot(sMax - b.point, wk));
        const double nMax = std::max(0.0, vm::dot(sMax - b.point, v.normal));
        if (params.gridSize > 0.0 && nMax < MinFrameExtent)
        {
          continue;
        }

        for (const auto& p : part)
        {
          const double rho = std::max(0.0, vm::dot(p - b.point, wk));
          if (rho <= PivotEps)
          {
            continue;
          }
          const double t = rho / rhoMaxPart;
          const double pb = vm::dot(p - b.point, b.dir);
          pts.push_back(b.point + b.dir * pb + wk * (t * wMax) + v.normal * (t * nMax));
        }
      }
    }

    auto uniquePts = deduplicatePoints(pts);
    if (uniquePts.size() < 4u || isCoplanar(uniquePts))
    {
      ++result.dropped;
      return;
    }

    Polyhedron3 hull{uniquePts};
    if (!hull.polyhedron() || !hull.closed())
    {
      ++result.dropped;
      return;
    }

    bool clippedEmpty = false;

    // Keep each part on its own side of B so the two parts never overlap.
    const auto divClip = hull.clip(vm::plane3d{b.point, -wk});
    if (divClip.empty())
    {
      clippedEmpty = true;
    }

    // Clip to the prism over input.face so nothing stands outside the face outline.
    if (!clippedEmpty)
    {
      for (const auto& sidePlane : faceSidePlanes)
      {
        const auto sideClip = hull.clip(sidePlane);
        if (sideClip.empty())
        {
          clippedEmpty = true;
          break;
        }
      }
    }

    if (!clippedEmpty && !hull.healEdges(MinFrameExtent))
    {
      clippedEmpty = true;
    }

    if (clippedEmpty || !hull.polyhedron() || !hull.closed())
    {
      ++result.dropped;
      return;
    }

    addCandidateBrush(hull.vertexPositions(), v.e, v.a, v.normal, result);
  };

  buildPart(part1, b.w1);
  buildPart(part2, b.w2);

  double maxBuiltHeight = 0.0;
  for (const auto& brushPts : result.brushes)
  {
    for (const auto& p : brushPts)
    {
      maxBuiltHeight = std::max(maxBuiltHeight, vm::dot(p - input.face.front(), v.normal));
    }
  }
  result.height = result.brushes.empty() ? 0.0 : maxBuiltHeight;
  return result;
}

Result<EdgeSweepResult> buildDome(
  const EdgeSweepInput& input,
  const ValidatedInput& v,
  const EdgeSweepParams& params,
  const int steps)
{
  const size_t m = input.face.size();
  double minR = std::numeric_limits<double>::max();
  double grabbedR = 0.0;

  for (const size_t idx : input.edges)
  {
    const vm::vec3d& q0 = input.face[idx];
    const vm::vec3d& q1 = input.face[(idx + 1u) % m];
    const vm::vec3d edgeDir = vm::normalize(q1 - q0);
    const double ri = vm::length(vm::cross(v.centroid - q0, edgeDir));
    minR = std::min(minR, ri);
    if (idx == v.grabbedEdge)
    {
      grabbedR = ri;
    }
  }

  const double h0 = minR;
  const double lift = std::max(0.0, params.lift);
  const double peakH = h0 + lift;
  const double across = std::max(0.0, params.across);

  const double thetaDrag =
    grabbedR > 1e-9 ? std::acos(std::clamp(1.0 - across / grabbedR, 0.0, 1.0)) : 0.0;
  const double theta = std::clamp(
    thetaDrag + params.rollAngle
      + static_cast<double>(params.rollNotches) * Quarter / static_cast<double>(steps),
    0.0,
    Quarter);

  EdgeSweepResult result;
  result.kind = EdgeSweepKind::Dome;
  result.angle = theta;
  result.height = peakH * std::sin(theta);

  if (theta <= 1e-9)
  {
    result.angle = 0.0;
    result.height = 0.0;
    return result;
  }

  // Snap the base/peak axis onto the face plane when the snapped point remains strictly
  // inside every face edge; otherwise keep the exact face centroid.
  vm::vec3d baseCenter = v.centroid;
  if (params.gridSize > 0.0)
  {
    const vm::vec3d cSnapped = snapPoint(v.centroid, params.gridSize);
    const vm::vec3d cProj =
      cSnapped - v.normal * vm::dot(cSnapped - v.centroid, v.normal);
    bool strictlyInside = true;
    for (size_t i = 0u; i < m; ++i)
    {
      const vm::vec3d& p0 = input.face[i];
      const vm::vec3d& p1 = input.face[(i + 1u) % m];
      const vm::vec3d edgeDir = vm::normalize(p1 - p0);
      vm::vec3d inN = vm::cross(v.normal, edgeDir);
      if (vm::is_zero(inN, 1e-9))
      {
        continue;
      }
      inN = vm::normalize(inN);
      if (vm::dot(inN, v.centroid - p0) < 0.0)
      {
        inN = -inN;
      }
      if (vm::dot(cProj - p0, inN) < MinFrameExtent)
      {
        strictlyInside = false;
        break;
      }
    }
    if (strictlyInside)
    {
      baseCenter = cProj;
    }
  }

  // Keep per-point snapping when every rib stays inside its vertical plane and inside
  // the face outline (e.g. a square Dome); otherwise snap each station's ring along the
  // rib curve to the nearest position whose height lands on the grid.
  const int nSlices = sliceCount(theta, steps);
  const double faceN = vm::dot(baseCenter, v.normal);

  bool usePerPointDomeSnap = false;
  if (params.gridSize > 0.0)
  {
    usePerPointDomeSnap = true;
    for (int j = 1; j <= nSlices && usePerPointDomeSnap; ++j)
    {
      const double phi = theta * static_cast<double>(j) / static_cast<double>(nSlices);
      const double oneMinusCos = 1.0 - std::cos(phi);
      const double hRaw = peakH * std::sin(phi);

      for (size_t idx = 0u; idx < m; ++idx)
      {
        const vm::vec3d& q0 = input.face[idx];
        const vm::vec3d& q1 = input.face[(idx + 1u) % m];
        const vm::vec3d sp0 =
          snapPoint(q0 + (baseCenter - q0) * oneMinusCos + v.normal * hRaw, params.gridSize);
        const vm::vec3d sp1 =
          snapPoint(q1 + (baseCenter - q1) * oneMinusCos + v.normal * hRaw, params.gridSize);

        const auto checkCornerRib =
          [&](const vm::vec3d& q, const vm::vec3d& sp, double& outFrac, double& outH) {
            const vm::vec3d ribHoriz = baseCenter - q;
            const double ribLen = vm::length(ribHoriz);
            if (ribLen <= EdgeLenEps)
            {
              return false;
            }
            const vm::vec3d ribDir = ribHoriz / ribLen;
            const vm::vec3d ribPlaneN = vm::cross(v.normal, ribDir);
            if (std::abs(vm::dot(sp - q, ribPlaneN)) > 1e-5)
            {
              return false;
            }
            const double sAlong = vm::dot(sp - q, ribDir);
            if (sAlong < -1e-5 || sAlong > ribLen + 1e-5)
            {
              return false;
            }
            outH = vm::dot(sp - baseCenter, v.normal);
            if (outH < -1e-5)
            {
              return false;
            }
            outFrac = std::clamp(sAlong / ribLen, 0.0, 1.0);
            return true;
          };

        double frac0 = 0.0;
        double h0Snapped = 0.0;
        double frac1 = 0.0;
        double h1Snapped = 0.0;
        if (
          !checkCornerRib(q0, sp0, frac0, h0Snapped)
          || !checkCornerRib(q1, sp1, frac1, h1Snapped)
          || std::abs(h0Snapped - h1Snapped) > 1e-5
          || std::abs(frac0 - frac1) > 1e-5)
        {
          usePerPointDomeSnap = false;
          break;
        }
      }
    }
  }

  if (usePerPointDomeSnap)
  {
    for (const size_t idx : input.edges)
    {
      const vm::vec3d& q0 = input.face[idx];
      const vm::vec3d& q1 = input.face[(idx + 1u) % m];

      std::vector<vm::vec3d> pts;
      pts.reserve(3u + static_cast<size_t>(nSlices) * 2u);
      pts.push_back(q0);
      pts.push_back(q1);
      pts.push_back(baseCenter);

      for (int j = 1; j <= nSlices; ++j)
      {
        const double phi = theta * static_cast<double>(j) / static_cast<double>(nSlices);
        const double oneMinusCos = 1.0 - std::cos(phi);
        const double hRaw = peakH * std::sin(phi);
        const vm::vec3d sp0 =
          snapPoint(q0 + (baseCenter - q0) * oneMinusCos + v.normal * hRaw, params.gridSize);
        const vm::vec3d sp1 =
          snapPoint(q1 + (baseCenter - q1) * oneMinusCos + v.normal * hRaw, params.gridSize);
        if (vm::dot(sp0 - baseCenter, v.normal) < MinFrameExtent)
        {
          continue;
        }
        pts.push_back(sp0);
        pts.push_back(sp1);
      }

      const vm::vec3d panelE = vm::normalize(q1 - q0);
      const vm::vec3d panelA = vm::normalize(vm::cross(v.normal, panelE));
      addCandidateBrush(pts, panelE, panelA, v.normal, result);
    }
  }
  else
  {
    double minFaceEdgeLen = std::numeric_limits<double>::max();
    for (size_t idx = 0u; idx < m; ++idx)
    {
      minFaceEdgeLen =
        std::min(minFaceEdgeLen, vm::distance(input.face[idx], input.face[(idx + 1u) % m]));
    }
    const bool closedDome = std::abs(theta - Quarter) <= 1e-6;
    const double peakSnappedH =
      params.gridSize > 0.0
        ? std::max(0.0, snapCoord(faceN + peakH * std::sin(theta), params.gridSize) - faceN)
        : peakH * std::sin(theta);

    std::vector<std::pair<double, double>> ribProfile;
    ribProfile.reserve(static_cast<size_t>(nSlices));
    for (int j = 1; j <= nSlices; ++j)
    {
      const double phi = theta * static_cast<double>(j) / static_cast<double>(nSlices);
      double oneMinusCos = 1.0 - std::cos(phi);
      double h = peakH * std::sin(phi);
      if (params.gridSize > 0.0)
      {
        h = std::max(0.0, snapCoord(faceN + h, params.gridSize) - faceN);
        if (h < MinFrameExtent)
        {
          continue;
        }
        if (closedDome && (j == nSlices || h >= peakSnappedH - 1e-6))
        {
          oneMinusCos = 1.0;
        }
        else
        {
          const double sinPhiSnap =
            peakH > 1e-9 ? std::clamp(h / peakH, 0.0, 1.0) : 0.0;
          const double phiSnap = std::min(theta, std::asin(sinPhiSnap));
          oneMinusCos = 1.0 - std::cos(phiSnap);
          if (closedDome && (1.0 - oneMinusCos) * minFaceEdgeLen < MinFrameExtent)
          {
            oneMinusCos = 1.0;
          }
        }
        if (
          !ribProfile.empty() && std::abs(ribProfile.back().second - h) <= 1e-6
          && std::abs(ribProfile.back().first - oneMinusCos) <= 1e-6)
        {
          continue;
        }
      }
      ribProfile.emplace_back(oneMinusCos, h);
    }

    for (const size_t idx : input.edges)
    {
      const vm::vec3d& q0 = input.face[idx];
      const vm::vec3d& q1 = input.face[(idx + 1u) % m];

      std::vector<vm::vec3d> pts;
      pts.reserve(3u + ribProfile.size() * 2u);
      pts.push_back(q0);
      pts.push_back(q1);
      pts.push_back(baseCenter);

      for (const auto& [oneMinusCos, h] : ribProfile)
      {
        pts.push_back(q0 + (baseCenter - q0) * oneMinusCos + v.normal * h);
        pts.push_back(q1 + (baseCenter - q1) * oneMinusCos + v.normal * h);
      }

      const vm::vec3d panelE = vm::normalize(q1 - q0);
      const vm::vec3d panelA = vm::normalize(vm::cross(v.normal, panelE));
      addCandidateBrush(pts, panelE, panelA, v.normal, result);
    }
  }

  if (params.gridSize > 0.0)
  {
    double maxBuiltHeight = 0.0;
    for (const auto& brushPts : result.brushes)
    {
      for (const auto& p : brushPts)
      {
        maxBuiltHeight = std::max(maxBuiltHeight, vm::dot(p - baseCenter, v.normal));
      }
    }
    result.height = result.brushes.empty() ? 0.0 : maxBuiltHeight;
  }

  return result;
}

} // namespace

EdgeSweepKind edgeSweepKind(const EdgeSweepInput& input)
{
  if (input.face.size() >= 5u || input.edges.size() >= 3u)
  {
    return EdgeSweepKind::Dome;
  }
  if (input.edges.size() == 2u)
  {
    return EdgeSweepKind::Fold;
  }
  return EdgeSweepKind::Bend;
}

double edgeSweepReach(const EdgeSweepInput& input)
{
  const auto validated = validateInput(input);
  if (validated.is_error())
  {
    return 0.0;
  }
  const ValidatedInput& v = validated.value();

  const auto kind = edgeSweepKind(input);
  if (kind == EdgeSweepKind::Bend)
  {
    return faceExtentAcross(input.face, v.s0, v.a);
  }

  if (kind == EdgeSweepKind::Fold)
  {
    const auto halfwayRes =
      computeHalfwayLine(input.face, v.normal, input.edges[0], input.edges[1]);
    if (halfwayRes.is_error())
    {
      return 0.0;
    }
    const vm::vec3d grabbedMid = (v.s0 + v.s1) * 0.5;
    return std::abs(vm::dot(grabbedMid - halfwayRes.value().point, halfwayRes.value().w1));
  }

  return vm::length(vm::cross(v.centroid - v.s0, v.e));
}

Result<EdgeSweepResult> sweepFaceEdges(
  const EdgeSweepInput& input, const EdgeSweepParams& params)
{
  auto validated = validateInput(input);
  if (validated.is_error())
  {
    return std::get<Error>(validated.error());
  }
  const ValidatedInput& v = validated.value();

  const int steps = std::clamp(params.steps, 1, 16);
  const auto kind = edgeSweepKind(input);

  if (kind == EdgeSweepKind::Bend)
  {
    return buildBend(input, v, params, steps);
  }
  if (kind == EdgeSweepKind::Fold)
  {
    return buildFold(input, v, params, steps);
  }
  return buildDome(input, v, params, steps);
}

} // namespace tb::mdl

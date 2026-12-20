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
#include "vm/scalar.h"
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

double resolveRollOffset(const EdgeSweepParams& params, const int steps)
{
  if (std::abs(params.rollAngle) > 1e-12)
  {
    return params.rollAngle;
  }
  return static_cast<double>(params.rollNotches) * Quarter / static_cast<double>(steps);
}

double computeBuiltHeight(
  const std::vector<std::vector<vm::vec3d>>& brushes,
  const vm::vec3d& faceOrigin,
  const vm::vec3d& normal)
{
  if (brushes.empty())
  {
    return 0.0;
  }
  double maxH = 0.0;
  for (const auto& brushPts : brushes)
  {
    for (const auto& p : brushPts)
    {
      maxH = std::max(maxH, vm::dot(p - faceOrigin, normal));
    }
  }
  return maxH;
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

std::vector<vm::vec3d> clipFacePolygonToStrip(
  const std::vector<vm::vec3d>& face,
  const vm::vec3d& s0,
  const vm::vec3d& a,
  const double R)
{
  auto clipped = clipConvexPolygonHalfPlane(face, s0 + a * R, -a);
  std::vector<vm::vec3d> cleaned;
  cleaned.reserve(clipped.size());
  for (const auto& pt : clipped)
  {
    if (cleaned.empty() || !vm::is_equal(cleaned.back(), pt, 1e-5))
    {
      cleaned.push_back(pt);
    }
  }
  if (cleaned.size() >= 2u && vm::is_equal(cleaned.front(), cleaned.back(), 1e-5))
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

  const Polyhedron3 poly{pts};
  if (!poly.polyhedron() || !poly.closed())
  {
    ++result.dropped;
    return;
  }

  const auto polyVerts = poly.vertexPositions();
  if (polyVerts.size() < 4u)
  {
    ++result.dropped;
    return;
  }

  for (const auto* face : poly.faces())
  {
    const vm::vec3d faceNormal = face->normal();
    if (vm::is_zero(faceNormal, 1e-9))
    {
      ++result.dropped;
      return;
    }
    double minDot = std::numeric_limits<double>::max();
    double maxDot = std::numeric_limits<double>::lowest();
    for (const auto& p : polyVerts)
    {
      const double d = vm::dot(p, faceNormal);
      minDot = std::min(minDot, d);
      maxDot = std::max(maxDot, d);
    }
    if (maxDot - minDot < MinFrameExtent)
    {
      ++result.dropped;
      return;
    }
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
  const double R)
{
  if (face.size() != 4u)
  {
    return false;
  }

  constexpr double RectEps = 1e-5;
  double eMinNear = std::numeric_limits<double>::max();
  double eMaxNear = std::numeric_limits<double>::lowest();
  double eMinFar = std::numeric_limits<double>::max();
  double eMaxFar = std::numeric_limits<double>::lowest();
  size_t nearCount = 0u;
  size_t farCount = 0u;

  for (const auto& p : face)
  {
    const double u = vm::dot(p - s0, a);
    const double pe = vm::dot(p - s0, e);
    if (std::abs(u) <= RectEps)
    {
      eMinNear = std::min(eMinNear, pe);
      eMaxNear = std::max(eMaxNear, pe);
      ++nearCount;
    }
    else if (std::abs(u - R) <= RectEps)
    {
      eMinFar = std::min(eMinFar, pe);
      eMaxFar = std::max(eMaxFar, pe);
      ++farCount;
    }
    else
    {
      return false;
    }
  }

  return nearCount == 2u && farCount == 2u && std::abs(eMinNear - eMinFar) <= RectEps
         && std::abs(eMaxNear - eMaxFar) <= RectEps
         && (eMaxNear - eMinNear) >= MinFrameExtent;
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
  const double lift = std::max(0.0, params.lift);
  if (across <= 1e-9)
  {
    return result;
  }

  // Active edge strip [0, R] across the face.
  double R = std::min(across, w);
  if (params.gridSize > 0.0 && across < w - 1e-6)
  {
    R = std::min(snapCoord(R, params.gridSize), w);
  }
  if (R < MinFrameExtent)
  {
    return result;
  }

  const std::vector<vm::vec3d> stripFace =
    R < w - 1e-6 ? clipFacePolygonToStrip(input.face, v.s0, v.a, R) : input.face;
  if (stripFace.size() < 3u || polygonArea(stripFace, v.normal) < AreaEps)
  {
    return result;
  }

  const double alpha = vm::to_radians(std::clamp(params.pitchAngle, -75.0, 75.0));
  const double cosAlpha = std::cos(alpha);
  const double sinAlpha = std::sin(alpha);
  const bool hasPitch = std::abs(alpha) > 1e-6;
  const vm::vec3d nP = hasPitch ? (v.normal * cosAlpha + v.a * sinAlpha) : v.normal;

  // Vertical (or pitched) riser extrusion below the curve when pulling away past the curve radius.
  double vertExt = std::max(0.0, lift - R);
  if (params.gridSize > 0.0 && vertExt > 0.0)
  {
    const bool axisAlignedNormal =
      !hasPitch
      && (std::abs(v.normal.x()) > 1.0 - 1e-6 || std::abs(v.normal.y()) > 1.0 - 1e-6
          || std::abs(v.normal.z()) > 1.0 - 1e-6);
    if (axisAlignedNormal)
    {
      const double faceN = vm::dot(v.s0, v.normal);
      vertExt = std::max(0.0, snapCoord(faceN + vertExt, params.gridSize) - faceN);
    }
    else
    {
      vertExt = std::max(0.0, snapCoord(vertExt, params.gridSize));
    }
  }
  if (vertExt < MinFrameExtent)
  {
    vertExt = 0.0;
  }

  const int elbowSegs = std::clamp(params.elbowSegments, 1, 16);
  const bool useInnerRadiusElbow = (elbowSegs >= 2) && (vertExt >= MinFrameExtent);

  bool riserBuilt = false;
  if (!useInnerRadiusElbow && vertExt >= MinFrameExtent)
  {
    std::vector<vm::vec3d> riserPts;
    riserPts.reserve(stripFace.size() * 2u);
    for (const auto& p : stripFace)
    {
      riserPts.push_back(p);
    }
    for (const auto& p : stripFace)
    {
      riserPts.push_back(p + nP * vertExt);
    }
    const size_t beforeRiser = result.brushes.size();
    addCandidateBrush(riserPts, v.e, v.a, v.normal, result);
    if (result.brushes.size() > beforeRiser)
    {
      riserBuilt = true;
    }
    else
    {
      vertExt = 0.0;
    }
  }

  const double rInner = useInnerRadiusElbow ? vertExt : 0.0;
  const double riserOffset = useInnerRadiusElbow ? 0.0 : vertExt;

  std::vector<vm::vec3d> basePoly;
  basePoly.reserve(stripFace.size());
  for (const auto& p : stripFace)
  {
    basePoly.push_back(p + nP * riserOffset);
  }

  const double angleOffset = resolveRollOffset(params, steps);
  const double baseTheta = vm::to_radians(std::clamp(params.arcTurnAngle, 1.0, 180.0));
  const double theta = std::clamp(baseTheta + angleOffset, 0.0, vm::Cd::pi());

  bool curveBuilt = false;
  double builtTheta = 0.0;

  if (theta > 1e-6)
  {
    double rhoMin = std::numeric_limits<double>::max();
    double rhoMax = std::numeric_limits<double>::lowest();
    double eMin = std::numeric_limits<double>::max();
    double eMax = std::numeric_limits<double>::lowest();
    std::vector<double> distinctRhos;
    std::vector<double> vertexRhos;
    std::vector<double> vertexEs;
    vertexRhos.reserve(stripFace.size());
    vertexEs.reserve(stripFace.size());

    for (const auto& p : stripFace)
    {
      const double u = vm::dot(p - v.s0, v.a);
      const double rho = std::max(0.0, R - u) + rInner;
      const double pe = vm::dot(p - v.s0, v.e);
      vertexRhos.push_back(rho);
      vertexEs.push_back(pe);
      rhoMin = std::min(rhoMin, rho);
      rhoMax = std::max(rhoMax, rho);
      eMin = std::min(eMin, pe);
      eMax = std::max(eMax, pe);
      const bool seenRho = std::ranges::any_of(distinctRhos, [&](const double existing) {
        return std::abs(existing - rho) <= 1e-5;
      });
      if (!seenRho)
      {
        distinctRhos.push_back(rho);
      }
    }

    const double rhoSpan = rhoMax - rhoMin;
    const double pivotAcross = R + rInner;
    const vm::vec3d refOrigin =
      v.s0 + v.e * (0.5 * (eMin + eMax)) + nP * riserOffset;
    const bool preferPerPointSnap = (params.gridSize <= 0.0) || (distinctRhos.size() <= 2u);
    const bool isRectStrip = canUseSingleBendBrush(stripFace, v.s0, v.e, v.a, R);
    const bool singleBrush =
      !useInnerRadiusElbow && (theta <= Quarter + 1e-6) && isRectStrip;

    const auto buildPlanarStationPts = [&](const vm::vec2d& aEnd, const vm::vec2d& bEnd) {
      std::vector<vm::vec3d> pts;
      pts.reserve(basePoly.size());
      for (size_t k = 0u; k < basePoly.size(); ++k)
      {
        const double t = rhoSpan > EdgeLenEps ? (vertexRhos[k] - rhoMin) / rhoSpan : 0.0;
        const vm::vec2d an = aEnd * (1.0 - t) + bEnd * t;
        pts.push_back(v.s0 + v.e * vertexEs[k] + v.a * an.x() + v.normal * an.y());
      }
      return pts;
    };

    const auto makeBendStationAt = [&](const double phi) -> std::optional<BendStation> {
      const double cosPhi = std::cos(phi);
      const double sinPhi = std::sin(phi);
      const vm::vec2d expectedFwd =
        vm::normalize(vm::vec2d{sinPhi * cosAlpha, cosPhi - sinPhi * sinAlpha});
      const bool isQuarter = !hasPitch && std::abs(phi - Quarter) <= 1e-6;

      if (preferPerPointSnap)
      {
        std::vector<vm::vec3d> pts;
        pts.reserve(basePoly.size());
        vm::vec2d sumA{0.0, 0.0};
        size_t countA = 0u;
        vm::vec2d sumB{0.0, 0.0};
        size_t countB = 0u;

        for (size_t k = 0u; k < basePoly.size(); ++k)
        {
          const auto& pBase = basePoly[k];
          const double rho = vertexRhos[k];
          const vm::vec3d turned =
            pBase + v.a * (rho - rho * cosPhi) + nP * (rho * sinPhi);
          const vm::vec3d sp = (params.gridSize > 0.0 && rho <= PivotEps)
                                 ? pBase
                                 : snapPoint(turned, params.gridSize);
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
          const bool quarterSquareOk =
            params.gridSize <= 0.0 || !isQuarter || std::abs(bEnd.x() - aEnd.x()) <= 1e-5;
          if (quarterSquareOk)
          {
            if (const auto fwd = stationForwardNormal(aEnd, bEnd))
            {
              if (vm::dot(*fwd, expectedFwd) > 1e-3)
              {
                bool planar = true;
                for (const auto& sp : pts)
                {
                  const vm::vec2d an{
                    vm::dot(sp - v.s0, v.a), vm::dot(sp - v.s0, v.normal)};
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
      }

      // Snap the outer swept extreme row and place every other vertex on the plane
      // through the pinned hinge row (or snapped inner elbow row) and the snapped outer row.
      const vm::vec3d qMin =
        refOrigin + v.a * (pivotAcross - rhoMin * cosPhi) + nP * (rhoMin * sinPhi);
      const vm::vec3d qMax =
        refOrigin + v.a * (pivotAcross - rhoMax * cosPhi) + nP * (rhoMax * sinPhi);
      const vm::vec3d sMin =
        rhoMin <= PivotEps ? qMin : snapPoint(qMin, params.gridSize);
      const vm::vec3d sMax = snapPoint(qMax, params.gridSize);

      const vm::vec2d aEnd{vm::dot(sMin - v.s0, v.a), vm::dot(sMin - v.s0, v.normal)};
      vm::vec2d bEnd{vm::dot(sMax - v.s0, v.a), vm::dot(sMax - v.s0, v.normal)};

      if (params.gridSize > 0.0 && isQuarter)
      {
        bEnd = vm::vec2d{aEnd.x(), bEnd.y()};
      }

      const auto fwd = stationForwardNormal(aEnd, bEnd);
      if (!fwd || vm::dot(*fwd, expectedFwd) <= 1e-3)
      {
        return std::nullopt;
      }

      return BendStation{buildPlanarStationPts(aEnd, bEnd), aEnd, bEnd, *fwd};
    };

    const int nSlices =
      useInnerRadiusElbow
        ? std::max(
            2,
            static_cast<int>(
              std::lround(static_cast<double>(elbowSegs) * theta / Quarter)))
        : std::max(
            1,
            static_cast<int>(
              std::lround(static_cast<double>(steps) * theta / Quarter)));
    const int nOuterSlices =
      useInnerRadiusElbow
        ? std::max(
            nSlices,
            static_cast<int>(
              std::lround(static_cast<double>(steps) * theta / Quarter)))
        : nSlices;
    std::vector<BendStation> stations;
    std::vector<double> stationPhis;
    stations.reserve(static_cast<size_t>(nSlices) + 1u);
    stationPhis.reserve(static_cast<size_t>(nSlices) + 1u);

    // Station 0 sits at the top of the riser (or directly on the face when riserOffset == 0).
    stations.push_back(BendStation{
      basePoly,
      vm::vec2d{pivotAcross - rhoMin + riserOffset * sinAlpha, riserOffset * cosAlpha},
      vm::vec2d{pivotAcross - rhoMax + riserOffset * sinAlpha, riserOffset * cosAlpha},
      vm::vec2d{0.0, 1.0},
    });
    stationPhis.push_back(0.0);

    const auto stationTurnDelta = [](const BendStation& prev, const BendStation& next) {
      const double crossCw = prev.fwdNormal.y() * next.fwdNormal.x()
                             - prev.fwdNormal.x() * next.fwdNormal.y();
      const double dot = vm::dot(prev.fwdNormal, next.fwdNormal);
      return std::atan2(crossCw, dot);
    };
    const auto prefixCumulativeTurn = [&](const size_t count) {
      double sum = 0.0;
      for (size_t idx = 1u; idx < count; ++idx)
      {
        sum += stationTurnDelta(stations[idx - 1u], stations[idx]);
      }
      return sum;
    };
    const bool wideTurn = theta > Quarter + 1e-6;
    const auto separatesPrefix = [&](const size_t count, const BendStation& cand) {
      if (count == 0u)
      {
        return true;
      }
      if (!wideTurn)
      {
        for (size_t idx = 0u; idx < count; ++idx)
        {
          if (!stationsSeparatePair(stations[idx], cand))
          {
            return false;
          }
        }
        return true;
      }
      if (!stationsSeparatePair(stations[count - 1u], cand))
      {
        return false;
      }
      const double dPsi = stationTurnDelta(stations[count - 1u], cand);
      if (dPsi <= 1e-5)
      {
        return false;
      }
      if (prefixCumulativeTurn(count) + dPsi > vm::Cd::pi() + 0.15)
      {
        return false;
      }
      if (
        riserBuilt && cand.fwdNormal.y() < -1e-6
        && cand.bEnd.x() < stations[0].aEnd.x() - 1e-3)
      {
        return false;
      }
      return true;
    };
    const auto separatesAll = [&](const BendStation& cand) {
      return separatesPrefix(stations.size(), cand);
    };

    for (int j = 1; j <= nSlices; ++j)
    {
      const double phi = theta * static_cast<double>(j) / static_cast<double>(nSlices);
      auto cand = makeBendStationAt(phi);
      if (!cand)
      {
        ++result.dropped;
        continue;
      }
      if (stationsEqual(stations.back().pts, cand->pts))
      {
        if (stations.size() > 1u)
        {
          stationPhis.back() = std::max(stationPhis.back(), phi);
        }
        continue;
      }

      if (params.gridSize <= 0.0)
      {
        stations.push_back(std::move(*cand));
        stationPhis.push_back(phi);
        continue;
      }

      if (separatesAll(*cand) && stationAdvancesCleanly(stations.back(), *cand, params.gridSize))
      {
        stations.push_back(std::move(*cand));
        stationPhis.push_back(phi);
      }
      else if (j == nSlices)
      {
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
          stationPhis.resize(keep);
          stations.push_back(std::move(*cand));
          stationPhis.push_back(phi);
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

    size_t lastBuiltStationIdx = 0u;
    if (stations.size() >= 2u)
    {
      if (singleBrush)
      {
        std::vector<vm::vec3d> allPts;
        allPts.reserve(stations.size() * basePoly.size());
        for (const auto& station : stations)
        {
          allPts.insert(allPts.end(), station.pts.begin(), station.pts.end());
        }
        const size_t beforeCurve = result.brushes.size();
        addCandidateBrush(allPts, v.e, v.a, v.normal, result);
        if (result.brushes.size() > beforeCurve)
        {
          curveBuilt = true;
          lastBuiltStationIdx = stations.size() - 1u;
          builtTheta = stationPhis[lastBuiltStationIdx];
        }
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

          bool builtWithOuter = false;
          if (useInnerRadiusElbow && isRectStrip && nOuterSlices > nSlices)
          {
            const double phi0 = stationPhis[j - 1u];
            const double phi1 = stationPhis[j];
            const vm::vec2d O0 = stations[j - 1u].bEnd;
            const vm::vec2d O1 = stations[j].bEnd;
            const vm::vec2d chord = O1 - O0;
            const double chordLen = vm::length(chord);
            if (chordLen >= MinFrameExtent)
            {
              const vm::vec2d outNormal = vm::vec2d{-chord.y(), chord.x()} / chordLen;
              std::vector<vm::vec3d> slicePtsWithOuter = slicePts;
              bool addedAnyOuter = false;
              for (int k = 1; k < nOuterSlices; ++k)
              {
                const double phiK =
                  theta * static_cast<double>(k) / static_cast<double>(nOuterSlices);
                if (phiK <= phi0 + 1e-6 || phiK >= phi1 - 1e-6)
                {
                  continue;
                }
                const vm::vec3d qOuter =
                  refOrigin + v.a * (pivotAcross - rhoMax * std::cos(phiK))
                  + nP * (rhoMax * std::sin(phiK));
                const vm::vec3d sOuter = snapPoint(qOuter, params.gridSize);
                const vm::vec2d an{
                  vm::dot(sOuter - v.s0, v.a), vm::dot(sOuter - v.s0, v.normal)};

                if (
                  vm::dot(an - stations[j - 1u].aEnd, stations[j - 1u].fwdNormal)
                    > MinFrameExtent
                  && vm::dot(an - stations[j].aEnd, stations[j].fwdNormal) < -MinFrameExtent
                  && vm::dot(an - O0, outNormal) > MinFrameExtent)
                {
                  slicePtsWithOuter.push_back(
                    v.s0 + v.e * eMin + v.a * an.x() + v.normal * an.y());
                  slicePtsWithOuter.push_back(
                    v.s0 + v.e * eMax + v.a * an.x() + v.normal * an.y());
                  addedAnyOuter = true;
                }
              }

              if (addedAnyOuter)
              {
                const size_t beforeOuter = result.brushes.size();
                const size_t droppedBeforeOuter = result.dropped;
                addCandidateBrush(slicePtsWithOuter, v.e, v.a, v.normal, result);
                if (result.brushes.size() > beforeOuter)
                {
                  builtWithOuter = true;
                  curveBuilt = true;
                  lastBuiltStationIdx = j;
                  builtTheta = stationPhis[j];
                }
                else
                {
                  result.dropped = droppedBeforeOuter;
                }
              }
            }
          }

          if (!builtWithOuter)
          {
            const size_t beforeSlice = result.brushes.size();
            addCandidateBrush(slicePts, v.e, v.a, v.normal, result);
            if (result.brushes.size() > beforeSlice)
            {
              curveBuilt = true;
              lastBuiltStationIdx = j;
              builtTheta = stationPhis[j];
            }
          }
        }
      }
    }

    // Exit-tangent / horizontal straight run past the far edge as a separate prism brush.
    const double exitStart =
      useInnerRadiusElbow && curveBuilt ? std::max(w, stations[lastBuiltStationIdx].aEnd.x())
                                        : w;
    const double horizExt = std::max(0.0, across - exitStart);
    const bool finalStationMatchesTheta =
      curveBuilt && lastBuiltStationIdx == stations.size() - 1u && builtTheta > 1e-6
      && std::abs(builtTheta - theta) <= 1e-6;
    if (horizExt >= MinFrameExtent && finalStationMatchesTheta)
    {
      const auto& last = stations[lastBuiltStationIdx];
      const vm::vec3d exitDir3d =
        vm::normalize(v.a * std::sin(builtTheta) + nP * std::cos(builtTheta));
      const vm::vec2d exitDir2d{
        vm::dot(exitDir3d, v.a), vm::dot(exitDir3d, v.normal)};
      const bool isQuarterExit = !hasPitch && std::abs(builtTheta - Quarter) <= 1e-6;
      const double minExitDot = hasPitch ? 0.05 : 0.5;
      const bool exitAligned =
        vm::dot(last.fwdNormal, exitDir2d) > minExitDot
        && (!isQuarterExit || std::abs(last.aEnd.x() - last.bEnd.x()) <= 1e-5);

      if (exitAligned)
      {
        const vm::vec3d exitDir = exitDir3d;
        const vm::vec3d shift = exitDir * horizExt;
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
              if (planar && vm::dot(*fwd, exitDir2d) > 1e-3)
              {
                cand = BendStation{std::move(pts), aEnd, bEnd, *fwd};
              }
            }
          }
        }

        if (!cand)
        {
          const vm::vec3d qMinS =
            v.s0 + v.e * (0.5 * (eMin + eMax))
            + v.a * (last.aEnd.x() + exitDir2d.x() * horizExt)
            + v.normal * (last.aEnd.y() + exitDir2d.y() * horizExt);
          const vm::vec3d qMaxS =
            v.s0 + v.e * (0.5 * (eMin + eMax))
            + v.a * (last.bEnd.x() + exitDir2d.x() * horizExt)
            + v.normal * (last.bEnd.y() + exitDir2d.y() * horizExt);
          const vm::vec3d sMinS = snapPoint(qMinS, params.gridSize);
          const vm::vec3d sMaxS = snapPoint(qMaxS, params.gridSize);

          vm::vec2d aEndS{vm::dot(sMinS - v.s0, v.a), vm::dot(sMinS - v.s0, v.normal)};
          vm::vec2d bEndS{vm::dot(sMaxS - v.s0, v.a), vm::dot(sMaxS - v.s0, v.normal)};

          if (params.gridSize > 0.0)
          {
            if (isQuarterExit)
            {
              aEndS = vm::vec2d{bEndS.x(), last.aEnd.y()};
              bEndS = vm::vec2d{bEndS.x(), last.bEnd.y()};
            }
            else
            {
              const double advA = vm::dot(aEndS - last.aEnd, exitDir2d);
              const double advB = vm::dot(bEndS - last.bEnd, exitDir2d);
              const double avgAdv = std::max(0.0, 0.5 * (advA + advB));
              aEndS = last.aEnd + exitDir2d * avgAdv;
              bEndS = last.bEnd + exitDir2d * avgAdv;
            }
          }

          if (const auto fwd = stationForwardNormal(aEndS, bEndS))
          {
            if (vm::dot(*fwd, exitDir2d) > 1e-3)
            {
              cand = BendStation{buildPlanarStationPts(aEndS, bEndS), aEndS, bEndS, *fwd};
            }
          }
        }

        if (cand && !stationsEqual(last.pts, cand->pts))
        {
          const double advA = vm::dot(cand->aEnd - last.aEnd, exitDir2d);
          const double advB = vm::dot(cand->bEnd - last.bEnd, exitDir2d);
          const double fwdA = vm::dot(cand->aEnd - last.aEnd, last.fwdNormal);
          const double fwdB = vm::dot(cand->bEnd - last.bEnd, last.fwdNormal);
          const double builtLen = 0.5 * (advA + advB);
          const bool validStraight =
            std::min(advA, advB) >= MinFrameExtent
            && std::min(fwdA, fwdB) >= MinFrameExtent && stationsSeparatePair(last, *cand)
            && (params.gridSize <= 0.0
                || stationAdvancesCleanly(last, *cand, params.gridSize));
          if (validStraight)
          {
            std::vector<vm::vec3d> straightPts;
            straightPts.reserve(last.pts.size() + cand->pts.size());
            straightPts.insert(straightPts.end(), last.pts.begin(), last.pts.end());
            straightPts.insert(straightPts.end(), cand->pts.begin(), cand->pts.end());
            const size_t beforeStraight = result.brushes.size();
            addCandidateBrush(straightPts, v.e, v.a, v.normal, result);
            if (result.brushes.size() > beforeStraight)
            {
              result.straight = builtLen;
            }
          }
        }
      }
    }
  }

  result.angle = curveBuilt ? builtTheta : 0.0;
  result.radius = !result.brushes.empty() ? R : 0.0;
  result.riser = riserBuilt ? vertExt : 0.0;
  result.innerRadius = useInnerRadiusElbow ? (curveBuilt ? rInner : 0.0) : result.riser;
  result.height = computeBuiltHeight(result.brushes, v.s0, v.normal);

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
  const double maxTheta =
    std::min(Quarter, vm::to_radians(std::clamp(params.arcTurnAngle, 1.0, 180.0)));
  const double theta = std::clamp(thetaDrag + resolveRollOffset(params, steps), 0.0, maxTheta);
  const double alpha = vm::to_radians(std::clamp(params.pitchAngle, -75.0, 75.0));
  const double cosAlpha = std::cos(alpha);
  const double sinAlpha = std::sin(alpha);
  const bool hasPitch = std::abs(alpha) > 1e-6;

  EdgeSweepResult result;
  result.kind = EdgeSweepKind::Fold;

  if (theta <= 1e-9)
  {
    result.angle = 0.0;
    result.height = 0.0;
    return result;
  }

  // Outward vertical side planes of the prism over input.face.
  // When alpha < 0 (negative pitch), skip the folded edges' outward boundary planes so
  // the arc can lean outward cleanly rather than being sliced into a vertical wall.
  std::vector<vm::plane3d> faceSidePlanes;
  faceSidePlanes.reserve(input.face.size());
  const size_t fm = input.face.size();
  const bool negativePitch = alpha < -1e-6;
  for (size_t i = 0u; i < fm; ++i)
  {
    if (negativePitch && std::ranges::find(input.edges, i) != input.edges.end())
    {
      continue;
    }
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
  double maxBuiltPhi = 0.0;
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

    const vm::vec3d partNormal =
      hasPitch ? (v.normal * cosAlpha - wk * sinAlpha) : v.normal;
    double partBuiltPhi = 0.0;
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
            p + wk * (rho * cosMinusOne) + partNormal * (kh * rho * sinPhi);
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
              partBuiltPhi = std::max(partBuiltPhi, phi);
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
          bRef + wk * (rhoMaxPart * cosPhi) + partNormal * (kh * rhoMaxPart * sinPhi);
        const vm::vec3d sMax = snapPoint(qMax, params.gridSize);
        const double wMax = vm::dot(sMax - b.point, wk);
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
        partBuiltPhi = std::max(partBuiltPhi, phi);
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

    const size_t beforePart = result.brushes.size();
    addCandidateBrush(hull.vertexPositions(), b.dir, wk, v.normal, result);
    if (result.brushes.size() > beforePart)
    {
      maxBuiltPhi = std::max(maxBuiltPhi, partBuiltPhi);
    }
  };

  buildPart(part1, b.w1);
  buildPart(part2, b.w2);

  result.angle = result.brushes.empty() ? 0.0 : maxBuiltPhi;
  result.height = computeBuiltHeight(result.brushes, input.face.front(), v.normal);
  return result;
}

Result<EdgeSweepResult> buildDome(
  const EdgeSweepInput& input,
  const ValidatedInput& v,
  const EdgeSweepParams& params,
  const int steps)
{
  const size_t m = input.face.size();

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

  // Compute h0 from ALL face edges relative to baseCenter so sweeping 1 edge at a time on
  // irregular 5+ polygons always produces panels meeting at the exact same peak height.
  double minR = std::numeric_limits<double>::max();
  for (size_t idx = 0u; idx < m; ++idx)
  {
    const vm::vec3d& q0 = input.face[idx];
    const vm::vec3d& q1 = input.face[(idx + 1u) % m];
    const vm::vec3d edgeDir = vm::normalize(q1 - q0);
    const double ri = vm::length(vm::cross(baseCenter - q0, edgeDir));
    minR = std::min(minR, ri);
  }

  const double grabbedR = vm::length(vm::cross(v.centroid - v.s0, v.e));
  const double h0 = minR;
  const double lift = std::max(0.0, params.lift);
  const double peakH = h0 + lift;
  const double across = std::max(0.0, params.across);

  const double thetaDrag =
    grabbedR > 1e-9 ? std::acos(std::clamp(1.0 - across / grabbedR, 0.0, 1.0)) : 0.0;
  const double maxTheta =
    std::min(Quarter, vm::to_radians(std::clamp(params.arcTurnAngle, 1.0, 180.0)));
  const double theta = std::clamp(thetaDrag + resolveRollOffset(params, steps), 0.0, maxTheta);
  const double alpha = vm::to_radians(std::clamp(params.pitchAngle, -75.0, 75.0));
  const double cosAlpha = std::cos(alpha);
  const double sinAlpha = std::sin(alpha);
  const bool hasPitch = std::abs(alpha) > 1e-6;
  const double effectivePeakH = hasPitch ? (peakH * cosAlpha) : peakH;

  EdgeSweepResult result;
  result.kind = EdgeSweepKind::Dome;

  if (theta <= 1e-9)
  {
    result.angle = 0.0;
    result.height = 0.0;
    return result;
  }

  // Keep per-point snapping when every rib stays inside its vertical plane and inside
  // the face outline (e.g. a square Dome); otherwise snap each station's ring along the
  // rib curve to the nearest position whose height lands on the grid.
  const int nSlices = sliceCount(theta, steps);
  const double faceN = vm::dot(baseCenter, v.normal);

  bool usePerPointDomeSnap = false;
  if (params.gridSize > 0.0 && !hasPitch)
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

  double maxBuiltPhi = 0.0;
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

      double panelBuiltPhi = 0.0;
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
        panelBuiltPhi = std::max(panelBuiltPhi, phi);
      }

      const vm::vec3d panelE = vm::normalize(q1 - q0);
      const vm::vec3d panelA = vm::normalize(vm::cross(v.normal, panelE));
      const size_t beforePanel = result.brushes.size();
      addCandidateBrush(pts, panelE, panelA, v.normal, result);
      if (result.brushes.size() > beforePanel)
      {
        maxBuiltPhi = std::max(maxBuiltPhi, panelBuiltPhi);
      }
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
        ? std::max(
            0.0, snapCoord(faceN + effectivePeakH * std::sin(theta), params.gridSize) - faceN)
        : effectivePeakH * std::sin(theta);

    struct RibEntry
    {
      double oneMinusCos;
      double h;
      double phi;
    };
    std::vector<RibEntry> ribProfile;
    ribProfile.reserve(static_cast<size_t>(nSlices));
    for (int j = 1; j <= nSlices; ++j)
    {
      const double phi = theta * static_cast<double>(j) / static_cast<double>(nSlices);
      const double cosPhi = std::cos(phi);
      const double sinPhi = std::sin(phi);
      double oneMinusCos =
        hasPitch ? std::min(1.0, 1.0 - cosPhi + sinPhi * cosPhi * sinAlpha)
                 : (1.0 - cosPhi);
      double h = effectivePeakH * sinPhi;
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
            effectivePeakH > 1e-9 ? std::clamp(h / effectivePeakH, 0.0, 1.0) : 0.0;
          const double phiSnap = std::min(theta, std::asin(sinPhiSnap));
          const double cosSnap = std::cos(phiSnap);
          const double sinSnap = std::sin(phiSnap);
          oneMinusCos =
            hasPitch ? std::min(1.0, 1.0 - cosSnap + sinSnap * cosSnap * sinAlpha)
                     : (1.0 - cosSnap);
          if (closedDome && (1.0 - oneMinusCos) * minFaceEdgeLen < MinFrameExtent)
          {
            oneMinusCos = 1.0;
          }
        }
        if (!ribProfile.empty() && std::abs(ribProfile.back().h - h) <= 1e-6)
        {
          ribProfile.back().oneMinusCos =
            std::max(ribProfile.back().oneMinusCos, oneMinusCos);
          ribProfile.back().phi = std::max(ribProfile.back().phi, phi);
          continue;
        }
      }
      ribProfile.push_back(RibEntry{oneMinusCos, h, phi});
    }

    const double profileMaxPhi = ribProfile.empty() ? 0.0 : ribProfile.back().phi;
    for (const size_t idx : input.edges)
    {
      const vm::vec3d& q0 = input.face[idx];
      const vm::vec3d& q1 = input.face[(idx + 1u) % m];
      const vm::vec3d panelE = vm::normalize(q1 - q0);
      const vm::vec3d panelA = vm::normalize(vm::cross(v.normal, panelE));

      if (hasPitch)
      {
        // Pitched dome profiles can inflect (pitch > +45 deg) or flare outward
        // (pitch < 0 deg), so emit one convex wedge slice per consecutive ring pair.
        double prevFrac = 0.0;
        double prevH = 0.0;
        for (const auto& entry : ribProfile)
        {
          std::vector<vm::vec3d> slicePts;
          slicePts.reserve(6u);
          slicePts.push_back(q0 + (baseCenter - q0) * prevFrac + v.normal * prevH);
          slicePts.push_back(q1 + (baseCenter - q1) * prevFrac + v.normal * prevH);
          slicePts.push_back(baseCenter + v.normal * prevH);
          slicePts.push_back(
            q0 + (baseCenter - q0) * entry.oneMinusCos + v.normal * entry.h);
          slicePts.push_back(
            q1 + (baseCenter - q1) * entry.oneMinusCos + v.normal * entry.h);
          slicePts.push_back(baseCenter + v.normal * entry.h);

          const size_t beforeSlice = result.brushes.size();
          addCandidateBrush(slicePts, panelE, panelA, v.normal, result);
          if (result.brushes.size() > beforeSlice)
          {
            prevFrac = entry.oneMinusCos;
            prevH = entry.h;
            maxBuiltPhi = std::max(maxBuiltPhi, entry.phi);
          }
        }
      }
      else
      {
        std::vector<vm::vec3d> pts;
        pts.reserve(3u + ribProfile.size() * 2u);
        pts.push_back(q0);
        pts.push_back(q1);
        pts.push_back(baseCenter);

        for (const auto& entry : ribProfile)
        {
          pts.push_back(q0 + (baseCenter - q0) * entry.oneMinusCos + v.normal * entry.h);
          pts.push_back(q1 + (baseCenter - q1) * entry.oneMinusCos + v.normal * entry.h);
        }

        const size_t beforePanel = result.brushes.size();
        addCandidateBrush(pts, panelE, panelA, v.normal, result);
        if (result.brushes.size() > beforePanel)
        {
          maxBuiltPhi = std::max(maxBuiltPhi, profileMaxPhi);
        }
      }
    }
  }

  result.angle = result.brushes.empty() ? 0.0 : maxBuiltPhi;
  result.height = computeBuiltHeight(result.brushes, baseCenter, v.normal);

  return result;
}

Result<EdgeSweepResult> buildStraightExtrusion(
  const EdgeSweepInput& input, const ValidatedInput& v, const EdgeSweepParams& params)
{
  EdgeSweepResult result;
  result.kind = EdgeSweepKind::Straight;

  const double w = faceExtentAcross(input.face, v.s0, v.a);
  if (w < EdgeLenEps)
  {
    return Error{"Face has zero extent across selected edge"};
  }

  double extLen = std::max(0.0, params.lift);
  if (extLen < MinFrameExtent)
  {
    return result;
  }

  double R = w;
  std::vector<vm::vec3d> stripFace;
  if (input.edges.size() == 1u)
  {
    R = std::min(std::max(0.0, params.across), w);
    if (R < MinFrameExtent)
    {
      return result;
    }
    if (params.gridSize > 0.0 && params.across < w - 1e-6)
    {
      const double snapped = snapCoord(R, params.gridSize);
      R = std::min(std::max(snapped, std::min(params.gridSize, w)), w);
    }
    if (R < MinFrameExtent)
    {
      return result;
    }
    stripFace =
      R < w - 1e-6 ? clipFacePolygonToStrip(input.face, v.s0, v.a, R) : input.face;
  }
  else
  {
    R = w;
    stripFace = input.face;
  }

  if (stripFace.size() < 3u || polygonArea(stripFace, v.normal) < AreaEps)
  {
    return result;
  }

  const double alpha = vm::to_radians(std::clamp(params.pitchAngle, -75.0, 75.0));
  const bool hasPitch = std::abs(alpha) > 1e-6;
  const vm::vec3d nP =
    hasPitch ? (v.normal * std::cos(alpha) + v.a * std::sin(alpha)) : v.normal;

  if (params.gridSize > 0.0 && extLen > 0.0)
  {
    const bool axisAlignedNormal =
      !hasPitch
      && (std::abs(v.normal.x()) > 1.0 - 1e-6 || std::abs(v.normal.y()) > 1.0 - 1e-6
          || std::abs(v.normal.z()) > 1.0 - 1e-6);
    if (axisAlignedNormal)
    {
      const double faceN = vm::dot(v.s0, v.normal);
      extLen = std::max(0.0, snapCoord(faceN + extLen, params.gridSize) - faceN);
    }
    else
    {
      extLen = std::max(0.0, snapCoord(extLen, params.gridSize));
    }
  }
  if (extLen < MinFrameExtent)
  {
    return result;
  }

  std::vector<vm::vec3d> prismPts;
  prismPts.reserve(stripFace.size() * 2u);
  for (const auto& p : stripFace)
  {
    prismPts.push_back(p);
  }
  for (const auto& p : stripFace)
  {
    prismPts.push_back(p + nP * extLen);
  }

  const size_t beforePrism = result.brushes.size();
  addCandidateBrush(prismPts, v.e, v.a, v.normal, result);
  if (result.brushes.size() > beforePrism)
  {
    result.kind = EdgeSweepKind::Straight;
    result.angle = 0.0;
    result.radius = R;
    result.riser = extLen;
    result.innerRadius = extLen;
    result.straight = extLen;
    result.height = computeBuiltHeight(result.brushes, v.s0, v.normal);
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

double edgeSweepFaceExtent(const EdgeSweepInput& input)
{
  const auto validated = validateInput(input);
  if (validated.is_error())
  {
    return 0.0;
  }
  const ValidatedInput& v = validated.value();
  return faceExtentAcross(input.face, v.s0, v.a);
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

  if (params.straightOnly)
  {
    return buildStraightExtrusion(input, v, params);
  }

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

std::optional<MultiSweepPlan> resolveMultiBrushSweep(
  const std::vector<MultiSweepBrushCandidate>& brushes, const vm::vec3d& dragDir)
{
  if (brushes.size() < 2u || !isFiniteVec(dragDir) || vm::is_zero(dragDir, 1e-9))
  {
    return std::nullopt;
  }
  for (const auto& brush : brushes)
  {
    if (brush.candidates.empty())
    {
      return std::nullopt;
    }
  }

  constexpr double ParallelCos = 0.70710678118654752440; // cos(45 deg)
  constexpr double BendMinDot = 0.25;
  constexpr double StraightMaxBendDot = 0.38268343236508977173; // sin(22.5 deg)
  constexpr double StraightMinNormalDot = 0.92387953251128675613; // cos(22.5 deg)

  const vm::vec3d dHat = vm::normalize(dragDir);
  const size_t brushCount = brushes.size();

  vm::vec3d centroid{0.0, 0.0, 0.0};
  for (const auto& brush : brushes)
  {
    centroid = centroid + brush.anchorPoint;
  }
  centroid = centroid / static_cast<double>(brushCount);

  std::vector<vm::vec3d> rVec(brushCount);
  std::vector<vm::vec3d> rHat(brushCount);
  std::vector<bool> hasRadial(brushCount, false);
  for (size_t i = 0u; i < brushCount; ++i)
  {
    rVec[i] = brushes[i].anchorPoint - centroid;
    if (!vm::is_zero(rVec[i], 1e-4))
    {
      rHat[i] = vm::normalize(rVec[i]);
      hasRadial[i] = true;
    }
    else
    {
      rHat[i] = vm::vec3d{0.0, 0.0, 0.0};
    }
  }

  // Step 1: Primary brush B_0 feasibility & initial tentative face
  const auto& b0 = brushes.front();
  size_t candIdx0 = 0u;
  bool straight0 = false;
  if (b0.fixedFace)
  {
    const auto& c0 = b0.candidates.front();
    const bool domeInPlane =
      c0.kind == EdgeSweepKind::Dome
      && vm::length(dHat - c0.normal * vm::dot(dHat, c0.normal)) > BendMinDot;
    if (
      !domeInPlane && std::abs(vm::dot(dHat, c0.inward)) <= BendMinDot
      && vm::dot(dHat, c0.normal) <= 0.5)
    {
      return std::nullopt;
    }
    candIdx0 = 0u;
    straight0 = false;
  }
  else
  {
    double bestBend = -std::numeric_limits<double>::infinity();
    double bestExtrude = -std::numeric_limits<double>::infinity();
    size_t bestExtrudeIdx = 0u;
    for (size_t ci = 0u; ci < b0.candidates.size(); ++ci)
    {
      const auto& c = b0.candidates[ci];
      const double bendAlign = vm::dot(dHat, c.inward);
      const double extrudeAlign = vm::dot(dHat, c.normal);
      bestBend = std::max(bestBend, bendAlign);
      if (extrudeAlign > bestExtrude)
      {
        bestExtrude = extrudeAlign;
        bestExtrudeIdx = ci;
      }
    }

    const bool canBend = bestBend > BendMinDot;
    const bool inStraightCone =
      bestBend < StraightMaxBendDot && bestExtrude >= StraightMinNormalDot;

    if (canBend && !inStraightCone)
    {
      double bestScore = -std::numeric_limits<double>::infinity();
      for (size_t ci = 0u; ci < b0.candidates.size(); ++ci)
      {
        const auto& c = b0.candidates[ci];
        const double bendAlign = vm::dot(dHat, c.inward);
        if (bendAlign <= BendMinDot)
        {
          continue;
        }
        const double extrudeAlign = vm::dot(dHat, c.normal);
        const double score =
          bendAlign + 0.10 * std::max(0.0, extrudeAlign) + (c.frontFacing ? 0.02 : 0.0);
        if (score > bestScore)
        {
          bestScore = score;
          candIdx0 = ci;
        }
      }
      straight0 = false;
    }
    else if (bestExtrude > 0.5)
    {
      candIdx0 = bestExtrudeIdx;
      straight0 = true;
    }
    else
    {
      return std::nullopt;
    }
  }

  const auto makeResolved = [&](
                              const size_t brushIndex,
                              const size_t candidateIndex,
                              const bool straightOnly) {
    const auto& c = brushes[brushIndex].candidates[candidateIndex];
    return MultiSweepResolvedBrush{
      brushIndex,
      candidateIndex,
      c.faceIndex,
      c.normal,
      c.inward,
      c.edgeDir,
      c.reach,
      brushes[brushIndex].fixedFace,
      straightOnly,
      false,
      c.faceExtent > 0.0 ? c.faceExtent : c.reach,
      c.kind,
    };
  };

  // Step 2: Group symmetries around C (only when !straight0 && hasRadial[0] and not every
  // brush already has a direct world-vector bend match, e.g., Case #4 diagonal radial drags)
  const auto hasDirectBend = [&](const MultiSweepBrushCandidate& brush) {
    if (brush.fixedFace)
    {
      return vm::dot(dHat, brush.candidates.front().inward) > BendMinDot;
    }
    double bestBend = -std::numeric_limits<double>::infinity();
    double bestExtrude = -std::numeric_limits<double>::infinity();
    for (const auto& c : brush.candidates)
    {
      bestBend = std::max(bestBend, vm::dot(dHat, c.inward));
      bestExtrude = std::max(bestExtrude, vm::dot(dHat, c.normal));
    }
    const bool inStraightCone =
      bestBend < StraightMaxBendDot && bestExtrude >= StraightMinNormalDot;
    return bestBend > BendMinDot && !inStraightCone;
  };
  const bool allHaveDirectBend = std::ranges::all_of(brushes, hasDirectBend);

  if (!straight0 && hasRadial[0] && !allHaveDirectBend)
  {
    const auto& c0 = b0.candidates[candIdx0];
    const vm::vec3d n0 = c0.normal;
    const vm::vec3d a0 = c0.inward;

    // Symmetry A: Convergent / Mirrored toward C
    if (vm::dot(a0, -rHat[0]) > 0.5)
    {
      const double n0Radial = vm::dot(n0, -rHat[0]);
      std::vector<size_t> matchedIndices(brushCount, 0u);
      matchedIndices[0] = candIdx0;
      bool allMatched = true;
      bool anyNonParallelInward = false;

      for (size_t i = 1u; i < brushCount; ++i)
      {
        if (!hasRadial[i])
        {
          allMatched = false;
          break;
        }
        bool found = false;
        size_t bestCi = 0u;
        double bestScore = -std::numeric_limits<double>::infinity();
        for (size_t ci = 0u; ci < brushes[i].candidates.size(); ++ci)
        {
          const auto& c = brushes[i].candidates[ci];
          const double inwardTowardC = vm::dot(c.inward, -rHat[i]);
          if (inwardTowardC <= 0.5)
          {
            continue;
          }
          const double nRadial = vm::dot(c.normal, -rHat[i]);
          const bool parallelNormal =
            vm::dot(c.normal, n0) >= ParallelCos
            && !(n0Radial < -0.35 && nRadial > 0.35)
            && !(n0Radial > 0.35 && nRadial < -0.35);
          const bool convergentNormal = n0Radial > 0.5 && nRadial > 0.5;
          if (!parallelNormal && !convergentNormal)
          {
            continue;
          }
          const double score = inwardTowardC + 0.5 * vm::dot(c.normal, n0);
          if (score > bestScore)
          {
            bestScore = score;
            bestCi = ci;
            found = true;
          }
        }
        if (!found)
        {
          allMatched = false;
          break;
        }
        matchedIndices[i] = bestCi;
        if (vm::dot(brushes[i].candidates[bestCi].inward, a0) < ParallelCos)
        {
          anyNonParallelInward = true;
        }
      }

      if (allMatched && anyNonParallelInward)
      {
        std::vector<MultiSweepResolvedBrush> resolved;
        resolved.reserve(brushCount);
        for (size_t i = 0u; i < brushCount; ++i)
        {
          resolved.push_back(makeResolved(i, matchedIndices[i], false));
        }
        return MultiSweepPlan{
          MultiSweepGroupMode::Mirrored, true, centroid, std::move(resolved)};
      }
    }

    // Symmetry B: Cyclic Tangential Radial Swirl around n0 & C
    std::vector<vm::vec3d> tVec(brushCount);
    bool allHavePerp = true;
    for (size_t i = 0u; i < brushCount; ++i)
    {
      const vm::vec3d rPerp = rVec[i] - n0 * vm::dot(rVec[i], n0);
      if (vm::is_zero(rPerp, 1e-4))
      {
        allHavePerp = false;
        break;
      }
      const vm::vec3d tRaw = vm::cross(n0, rPerp);
      if (vm::is_zero(tRaw, 1e-4))
      {
        allHavePerp = false;
        break;
      }
      tVec[i] = vm::normalize(tRaw);
    }

    if (allHavePerp && std::abs(vm::dot(a0, tVec[0])) > 0.5)
    {
      const double swirlSign = vm::dot(a0, tVec[0]) >= 0.0 ? 1.0 : -1.0;
      std::vector<size_t> matchedIndices(brushCount, 0u);
      matchedIndices[0] = candIdx0;
      bool allMatched = true;
      bool anyNonParallelInward = false;

      for (size_t i = 1u; i < brushCount; ++i)
      {
        bool found = false;
        size_t bestCi = 0u;
        double bestScore = -std::numeric_limits<double>::infinity();
        for (size_t ci = 0u; ci < brushes[i].candidates.size(); ++ci)
        {
          const auto& c = brushes[i].candidates[ci];
          const double normalDot = vm::dot(c.normal, n0);
          const double tangDot = swirlSign * vm::dot(c.inward, tVec[i]);
          if (normalDot < ParallelCos || tangDot <= 0.5)
          {
            continue;
          }
          const double score = tangDot + 0.5 * normalDot;
          if (score > bestScore)
          {
            bestScore = score;
            bestCi = ci;
            found = true;
          }
        }
        if (!found)
        {
          allMatched = false;
          break;
        }
        matchedIndices[i] = bestCi;
        if (vm::dot(brushes[i].candidates[bestCi].inward, a0) < ParallelCos)
        {
          anyNonParallelInward = true;
        }
      }

      if (allMatched && anyNonParallelInward)
      {
        std::vector<MultiSweepResolvedBrush> resolved;
        resolved.reserve(brushCount);
        for (size_t i = 0u; i < brushCount; ++i)
        {
          resolved.push_back(makeResolved(i, matchedIndices[i], false));
        }
        return MultiSweepPlan{
          MultiSweepGroupMode::Radial, true, centroid, std::move(resolved)};
      }
    }
  }

  // Step 3: General World-Vector Resolution with Bend-Axis omega = n x a Coherence
  // Pass 3a: Compute omegaRef from unambiguous bending brushes
  vm::vec3d omegaSum{0.0, 0.0, 0.0};
  for (const auto& brush : brushes)
  {
    if (brush.fixedFace)
    {
      continue;
    }

    double bestBend = -std::numeric_limits<double>::infinity();
    double secondBend = -std::numeric_limits<double>::infinity();
    double bestExtrude = -std::numeric_limits<double>::infinity();
    size_t bestBendIdx = 0u;
    for (size_t ci = 0u; ci < brush.candidates.size(); ++ci)
    {
      const auto& c = brush.candidates[ci];
      const double bendAlign = vm::dot(dHat, c.inward);
      const double extrudeAlign = vm::dot(dHat, c.normal);
      bestExtrude = std::max(bestExtrude, extrudeAlign);
      if (bendAlign > bestBend)
      {
        secondBend = bestBend;
        bestBend = bendAlign;
        bestBendIdx = ci;
      }
      else if (bendAlign > secondBend)
      {
        secondBend = bendAlign;
      }
    }

    const bool inStraightCone =
      bestBend < StraightMaxBendDot && bestExtrude >= StraightMinNormalDot;
    const bool uniqueBest =
      brush.candidates.size() == 1u || (bestBend - secondBend) > 0.15;
    if (bestBend > BendMinDot && !inStraightCone && uniqueBest)
    {
      const auto& c = brush.candidates[bestBendIdx];
      omegaSum = omegaSum + vm::cross(c.normal, c.inward);
    }
  }
  const bool hasOmegaRef = !vm::is_zero(omegaSum, 1e-4);
  const vm::vec3d omegaRef =
    hasOmegaRef ? vm::normalize(omegaSum) : vm::vec3d{0.0, 0.0, 0.0};

  // Pass 3b: Resolve every brush i = 0..K-1
  std::vector<MultiSweepResolvedBrush> resolved;
  resolved.reserve(brushCount);
  for (size_t i = 0u; i < brushCount; ++i)
  {
    const auto& brush = brushes[i];
    size_t chosenIdx = 0u;
    bool straightOnly = false;
    if (brush.fixedFace)
    {
      chosenIdx = 0u;
      straightOnly = false;
    }
    else
    {
      double bestBend = -std::numeric_limits<double>::infinity();
      double bestExtrude = -std::numeric_limits<double>::infinity();
      size_t bestExtrudeIdx = 0u;
      for (size_t ci = 0u; ci < brush.candidates.size(); ++ci)
      {
        const auto& c = brush.candidates[ci];
        const double bendAlign = vm::dot(dHat, c.inward);
        const double extrudeAlign = vm::dot(dHat, c.normal);
        bestBend = std::max(bestBend, bendAlign);
        if (extrudeAlign > bestExtrude)
        {
          bestExtrude = extrudeAlign;
          bestExtrudeIdx = ci;
        }
      }

      if (bestBend < StraightMaxBendDot && bestExtrude >= StraightMinNormalDot)
      {
        chosenIdx = bestExtrudeIdx;
        straightOnly = true;
      }
      else if (bestBend > BendMinDot)
      {
        double bestScore = -std::numeric_limits<double>::infinity();
        for (size_t ci = 0u; ci < brush.candidates.size(); ++ci)
        {
          const auto& c = brush.candidates[ci];
          const double bendAlign = vm::dot(dHat, c.inward);
          if (bendAlign <= BendMinDot)
          {
            continue;
          }
          const double extrudeAlign = vm::dot(dHat, c.normal);
          const double omegaAlign =
            hasOmegaRef ? vm::dot(vm::cross(c.normal, c.inward), omegaRef) : 0.0;
          const double score =
            bendAlign + 0.15 * std::max(0.0, extrudeAlign) + 0.20 * omegaAlign
            + (c.frontFacing ? 0.01 : 0.0);
          if (score > bestScore)
          {
            bestScore = score;
            chosenIdx = ci;
          }
        }
        straightOnly = false;
      }
      else if (bestExtrude > 0.5)
      {
        chosenIdx = bestExtrudeIdx;
        straightOnly = true;
      }
      else
      {
        double bestFallbackBend = -std::numeric_limits<double>::infinity();
        double bestFallbackExt = -std::numeric_limits<double>::infinity();
        for (size_t ci = 0u; ci < brush.candidates.size(); ++ci)
        {
          const auto& c = brush.candidates[ci];
          const double bendAlign = vm::dot(dHat, c.inward);
          const double extrudeAlign = vm::dot(dHat, c.normal);
          if (
            bendAlign > bestFallbackBend + 1e-6
            || (std::abs(bendAlign - bestFallbackBend) <= 1e-6
                && extrudeAlign > bestFallbackExt))
          {
            bestFallbackBend = bendAlign;
            bestFallbackExt = extrudeAlign;
            chosenIdx = ci;
          }
        }
        straightOnly = false;
      }
    }

    resolved.push_back(makeResolved(i, chosenIdx, straightOnly));
  }

  // Pass 3c: Detect facing mirrored lift around centroid
  for (size_t i = 1u; i < brushCount; ++i)
  {
    if (!resolved[0].straightOnly && !resolved[i].straightOnly)
    {
      if (
        vm::dot(resolved[i].inward, resolved[0].inward) >= ParallelCos && hasRadial[0]
        && hasRadial[i] && vm::dot(resolved[0].normal, -rHat[0]) > 0.5
        && vm::dot(resolved[i].normal, -rHat[i]) > 0.5
        && vm::dot(resolved[i].normal, resolved[0].normal) < ParallelCos)
      {
        resolved[i].mirrorLiftFromPrimary = true;
      }
    }
  }

  // Pass 3d: Classify group mode
  const bool anyStraight =
    std::ranges::any_of(resolved, [](const auto& b) { return b.straightOnly; });
  const bool anyMirrorLift =
    std::ranges::any_of(resolved, [](const auto& b) { return b.mirrorLiftFromPrimary; });
  const bool allParallelInward = std::ranges::all_of(resolved, [&](const auto& b) {
    if (b.fixedFace || resolved[0].fixedFace)
    {
      if (
        (b.kind == EdgeSweepKind::Dome || resolved[0].kind == EdgeSweepKind::Dome)
        && vm::dot(b.normal, resolved[0].normal) >= ParallelCos)
      {
        return true;
      }
      return std::abs(vm::dot(b.inward, resolved[0].inward)) >= ParallelCos;
    }
    return vm::dot(b.inward, resolved[0].inward) >= ParallelCos;
  });
  const bool allParallelNormal = std::ranges::all_of(resolved, [&](const auto& b) {
    return vm::dot(b.normal, resolved[0].normal) >= ParallelCos;
  });

  MultiSweepGroupMode mode = MultiSweepGroupMode::Radial;
  if (anyStraight)
  {
    mode = MultiSweepGroupMode::Heterogenous;
  }
  else if (allParallelNormal && allParallelInward)
  {
    mode = MultiSweepGroupMode::Identical;
  }
  else if (anyMirrorLift || (allParallelInward && !allParallelNormal))
  {
    mode = MultiSweepGroupMode::Mirrored;
  }
  else
  {
    mode = MultiSweepGroupMode::Radial;
  }

  return MultiSweepPlan{mode, false, centroid, std::move(resolved)};
}

std::vector<MultiSweepBrushDrive> evaluateMultiBrushSweep(
  const MultiSweepPlan& plan,
  const vm::vec3d& worldDelta,
  const double maxDist,
  const double gridStep)
{
  if (plan.brushes.empty())
  {
    return {};
  }

  const auto clampAndSnap = [&](double v) {
    if (!std::isfinite(v))
    {
      return 0.0;
    }
    v = std::clamp(v, 0.0, maxDist);
    if (gridStep > 0.0)
    {
      v = std::round(v / gridStep) * gridStep;
    }
    return std::clamp(v, 0.0, maxDist);
  };

  const auto& b0 = plan.brushes.front();
  std::vector<MultiSweepBrushDrive> drives(plan.brushes.size());

  if (plan.symmetricLockstep)
  {
    const double a0 = clampAndSnap(vm::dot(worldDelta, b0.inward));
    const double l0 = clampAndSnap(vm::dot(worldDelta, b0.normal));
    for (auto& drive : drives)
    {
      drive = MultiSweepBrushDrive{a0, l0, false};
    }
    return drives;
  }

  // Pass 1: non-straight brushes
  double maxBendR = 0.0;
  for (size_t i = 0u; i < plan.brushes.size(); ++i)
  {
    const auto& b = plan.brushes[i];
    if (b.straightOnly)
    {
      continue;
    }

    double rawAcross = vm::dot(worldDelta, b.inward);
    if (b.fixedFace)
    {
      if (b.kind == EdgeSweepKind::Dome)
      {
        const vm::vec3d inPlane = worldDelta - b.normal * vm::dot(worldDelta, b.normal);
        rawAcross = std::max(std::abs(rawAcross), vm::length(inPlane));
      }
      else if (i > 0u)
      {
        rawAcross = std::abs(rawAcross);
        if (rawAcross <= 1e-6 && !b0.straightOnly && drives[0].across > 0.0)
        {
          const double scale = b0.reach > 1e-6 ? (b.reach / b0.reach) : 1.0;
          rawAcross = drives[0].across * scale;
        }
      }
    }
    const double across = clampAndSnap(rawAcross);
    const double lift = b.mirrorLiftFromPrimary
                          ? clampAndSnap(vm::dot(worldDelta, b0.normal))
                          : clampAndSnap(vm::dot(worldDelta, b.normal));
    drives[i] = MultiSweepBrushDrive{across, lift, false};
    maxBendR = std::max(maxBendR, std::min(across, b.reach));
  }

  const double primaryBendR =
    !b0.straightOnly ? std::min(drives[0].across, b0.reach) : 0.0;
  const double refR = (primaryBendR >= 0.5) ? primaryBendR : maxBendR;

  // Pass 2: straightOnly brushes
  for (size_t i = 0u; i < plan.brushes.size(); ++i)
  {
    const auto& b = plan.brushes[i];
    if (!b.straightOnly)
    {
      continue;
    }

    const double maxStrip = b.faceExtent > 0.0 ? b.faceExtent : b.reach;
    const double extLen = clampAndSnap(vm::dot(worldDelta, b.normal));
    const double parallelExpand = clampAndSnap(vm::dot(worldDelta, b.inward));
    const double baseStrip = (refR >= 0.5) ? refR : std::min(extLen, maxStrip);
    double stripW = std::min(baseStrip + parallelExpand, maxStrip);
    if (stripW >= MinFrameExtent && gridStep > 0.0 && stripW < maxStrip - 1e-6)
    {
      const double snapped = std::round(stripW / gridStep) * gridStep;
      stripW = std::min(std::max(snapped, std::min(gridStep, maxStrip)), maxStrip);
    }
    drives[i] = MultiSweepBrushDrive{stripW, extLen, true};
  }

  return drives;
}

} // namespace tb::mdl

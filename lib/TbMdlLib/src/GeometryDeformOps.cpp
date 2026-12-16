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

#include "mdl/GeometryDeformOps.h"

#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/MapFormat.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/SurfaceAttributes.h"
#include "mdl/UvAttributes.h"

#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/mat.h"
#include "vm/mat_ext.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace tb::mdl
{
namespace
{

vm::vec3d snapPoint(const vm::vec3d& p, const double gridStep)
{
  const double step = std::max(1e-3, gridStep);
  return vm::vec3d{
    std::round(p.x() / step) * step,
    std::round(p.y() / step) * step,
    std::round(p.z() / step) * step};
}

const BrushEdge* findMatchingEdge(const Brush& brush, const vm::segment3d& seg)
{
  constexpr double EdgeMatchEps = 0.25;
  for (const auto* edge : brush.edges())
  {
    const vm::vec3d a = edge->firstVertex()->position();
    const vm::vec3d b = edge->secondVertex()->position();
    const bool matchFwd =
      vm::distance(a, seg.start()) <= EdgeMatchEps && vm::distance(b, seg.end()) <= EdgeMatchEps;
    const bool matchRev =
      vm::distance(a, seg.end()) <= EdgeMatchEps && vm::distance(b, seg.start()) <= EdgeMatchEps;
    if (matchFwd || matchRev)
    {
      return edge;
    }
  }
  return nullptr;
}

const BrushFace* findClosestFaceByNormal(
  const std::vector<BrushFace>& faces, const vm::vec3d& normal)
{
  const BrushFace* best = nullptr;
  double bestDot = -2.0;
  for (const auto& f : faces)
  {
    const double d = vm::dot(f.normal(), normal);
    if (d > bestDot)
    {
      bestDot = d;
      best = &f;
    }
  }
  return best;
}

Result<BrushFace> makePlaneClipFace(
  const vm::vec3d& pointOnPlane,
  const vm::vec3d& outwardNormal,
  const std::vector<BrushFace>& attributeSourceFaces,
  const MapFormat mapFormat)
{
  const vm::vec3d n = vm::normalize(outwardNormal);
  const vm::vec3d ref =
    std::abs(n.z()) < 0.9 ? vm::vec3d{0, 0, 1} : vm::vec3d{1, 0, 0};
  const vm::vec3d t = vm::normalize(vm::cross(ref, n));
  const vm::vec3d b = vm::normalize(vm::cross(n, t));

  const vm::vec3d p0 = pointOnPlane;
  const vm::vec3d p1 = pointOnPlane + b * 64.0;
  const vm::vec3d p2 = pointOnPlane + t * 64.0;

  const auto* src = findClosestFaceByNormal(attributeSourceFaces, n);
  const std::string mat = src ? src->materialName() : BrushFace::NoMaterialName;

  return BrushFace::create(
           p0, p1, p2, mat, UvAttributes{}, SurfaceAttributes{}, mapFormat)
         | kdl::transform([&](BrushFace clipFace) {
             if (vm::dot(clipFace.normal(), n) < 0.0)
             {
               clipFace.invert();
             }
             if (src)
             {
               clipFace.copyAttributes(*src);
             }
             return clipFace;
           });
}

vm::vec3d twistPoint(
  const vm::vec3d& p,
  const vm::vec3d& axisDir,
  const vm::vec3d& pivot,
  const double minProj,
  const double span,
  const double totalAngle,
  const bool centered)
{
  const double proj = vm::dot(p, axisDir);
  const double t = std::clamp((proj - minProj) / span, 0.0, 1.0);
  const double ang = centered ? totalAngle * (t - 0.5) : totalAngle * t;
  const auto rot = vm::rotation_matrix(axisDir, ang);
  return pivot + rot * (p - pivot);
}

void copyBestRotatedFaceAttributes(
  Brush& newBrush, const Brush& origBrush, const vm::mat4x4d& invRot)
{
  newBrush.cloneFaceAttributesFrom(origBrush);
  for (size_t i = 0u; i < newBrush.faceCount(); ++i)
  {
    auto& dstFace = newBrush.face(i);
    const vm::vec3d unrotatedNormal = vm::normalize(invRot * dstFace.normal());
    if (const auto* src = findClosestFaceByNormal(origBrush.faces(), unrotatedNormal))
    {
      dstFace.copyAttributes(*src);
    }
  }
}

std::vector<Brush> sliceBrushAlongAxis(
  const Brush& origBrush,
  const vm::vec3d& axisDir,
  const int sliceCount,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds)
{
  if (sliceCount <= 1)
  {
    return {origBrush};
  }

  double minProj = std::numeric_limits<double>::max();
  double maxProj = std::numeric_limits<double>::lowest();
  for (const auto* v : origBrush.vertices())
  {
    const double d = vm::dot(v->position(), axisDir);
    minProj = std::min(minProj, d);
    maxProj = std::max(maxProj, d);
  }

  const double span = maxProj - minProj;
  if (span < 2.0)
  {
    return {origBrush};
  }

  const vm::vec3d anyOrigin = origBrush.bounds().center();
  const double centerProj = vm::dot(anyOrigin, axisDir);

  std::vector<Brush> slabs;
  slabs.reserve(static_cast<size_t>(sliceCount));

  Brush remainder = origBrush;
  for (int i = 0; i < sliceCount - 1; ++i)
  {
    const double cutProj =
      minProj + span * (static_cast<double>(i + 1) / static_cast<double>(sliceCount));
    const vm::vec3d ptOnPlane = anyOrigin + axisDir * (cutProj - centerProj);

    auto lowerFace = makePlaneClipFace(ptOnPlane, axisDir, remainder.faces(), mapFormat);
    auto upperFace = makePlaneClipFace(ptOnPlane, -axisDir, remainder.faces(), mapFormat);
    if (lowerFace.is_error() || upperFace.is_error())
    {
      break;
    }

    Brush lower = remainder;
    Brush upper = remainder;
    if (lower.clip(worldBounds, std::move(lowerFace.value())).is_success()
        && upper.clip(worldBounds, std::move(upperFace.value())).is_success())
    {
      slabs.push_back(std::move(lower));
      remainder = std::move(upper);
    }
    else
    {
      break;
    }
  }
  slabs.push_back(std::move(remainder));
  return slabs;
}

double polygonArea2D(const std::vector<vm::vec2d>& poly)
{
  if (poly.size() < 3u)
  {
    return 0.0;
  }
  double area2 = 0.0;
  for (size_t i = 0u; i < poly.size(); ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1u) % poly.size()];
    area2 += a.x() * b.y() - a.y() * b.x();
  }
  return 0.5 * area2;
}

std::vector<vm::vec2d> clipPolygonHalfPlane2D(
  const std::vector<vm::vec2d>& poly,
  const vm::vec2d& planePt,
  const vm::vec2d& inwardNormal,
  const double insetDist)
{
  if (poly.empty())
  {
    return {};
  }
  constexpr double Eps = 1e-9;
  std::vector<vm::vec2d> out;
  out.reserve(poly.size() + 1u);

  const auto eval = [&](const vm::vec2d& p) {
    return vm::dot(p - planePt, inwardNormal) - insetDist;
  };

  for (size_t i = 0u; i < poly.size(); ++i)
  {
    const vm::vec2d& a = poly[i];
    const vm::vec2d& b = poly[(i + 1u) % poly.size()];
    const double da = eval(a);
    const double db = eval(b);
    const bool aIn = da >= -Eps;
    const bool bIn = db >= -Eps;

    if (aIn && bIn)
    {
      out.push_back(b);
    }
    else if (aIn && !bIn)
    {
      const double denom = da - db;
      if (std::abs(denom) > 1e-12)
      {
        const double t = std::clamp(da / denom, 0.0, 1.0);
        out.push_back(a + (b - a) * t);
      }
    }
    else if (!aIn && bIn)
    {
      const double denom = da - db;
      if (std::abs(denom) > 1e-12)
      {
        const double t = std::clamp(da / denom, 0.0, 1.0);
        out.push_back(a + (b - a) * t);
      }
      out.push_back(b);
    }
  }

  std::vector<vm::vec2d> cleaned;
  cleaned.reserve(out.size());
  for (const auto& pt : out)
  {
    if (cleaned.empty() || vm::distance(cleaned.back(), pt) > 1e-6)
    {
      cleaned.push_back(pt);
    }
  }
  if (cleaned.size() >= 2u && vm::distance(cleaned.front(), cleaned.back()) <= 1e-6)
  {
    cleaned.pop_back();
  }
  return cleaned;
}

bool insetFacePolygonValid(
  const std::vector<vm::vec2d>& poly,
  const std::vector<vm::vec2d>& inwardNormals,
  const double insetDist,
  const double minRemainingEdge)
{
  std::vector<vm::vec2d> clipped = poly;
  for (size_t i = 0u; i < poly.size(); ++i)
  {
    clipped = clipPolygonHalfPlane2D(clipped, poly[i], inwardNormals[i], insetDist);
    if (clipped.size() < 3u)
    {
      return false;
    }
  }

  const double area = std::abs(polygonArea2D(clipped));
  const double minArea = std::max(0.5, 0.4 * minRemainingEdge * minRemainingEdge);
  if (!std::isfinite(area) || area < minArea)
  {
    return false;
  }

  double longestEdge = 0.0;
  for (size_t i = 0u; i < clipped.size(); ++i)
  {
    const double len = vm::distance(clipped[i], clipped[(i + 1u) % clipped.size()]);
    if (!std::isfinite(len) || len < minRemainingEdge * 0.95)
    {
      return false;
    }
    longestEdge = std::max(longestEdge, len);
  }
  if (longestEdge <= 1e-6)
  {
    return false;
  }
  const double altitude = (2.0 * area) / longestEdge;
  return std::isfinite(altitude) && altitude >= std::max(0.5, minRemainingEdge * 0.5);
}

bool hasSliverGeometry(const Brush& brush, const double minEdgeLength)
{
  if (!brush.closed() || brush.faceCount() < 4u)
  {
    return true;
  }

  for (const auto* edge : brush.edges())
  {
    if (!edge || !edge->firstVertex() || !edge->secondVertex())
    {
      return true;
    }
    const double len =
      vm::distance(edge->firstVertex()->position(), edge->secondVertex()->position());
    if (!std::isfinite(len) || len < minEdgeLength)
    {
      return true;
    }
  }

  for (const auto& face : brush.faces())
  {
    if (!face.geometry() || face.vertexCount() < 3u)
    {
      return true;
    }
    const double area = face.area();
    if (!std::isfinite(area) || area < 0.5)
    {
      return true;
    }
    double longestEdge = 0.0;
    for (const auto* edge : face.edges())
    {
      if (edge && edge->firstVertex() && edge->secondVertex())
      {
        const double len =
          vm::distance(edge->firstVertex()->position(), edge->secondVertex()->position());
        longestEdge = std::max(longestEdge, len);
      }
    }
    if (!std::isfinite(longestEdge) || longestEdge <= 1e-6)
    {
      return true;
    }
    const double altitude = (2.0 * area) / longestEdge;
    if (!std::isfinite(altitude) || altitude < 0.5)
    {
      return true;
    }
  }

  return false;
}

struct BevelEdgeSpec
{
  vm::segment3d segment;
  vm::vec3d midpoint;
  vm::vec3d edgeVec;
  vm::vec3d uBisector;
  vm::vec3d uPerp;
  double cosPhi = 0.0;
  double sinPhi = 0.0;
  double phi = 0.0;
};

std::optional<BevelEdgeSpec> makeBevelEdgeSpec(
  const Brush& origBrush, const BrushEdge& edge)
{
  if (!edge.firstFace() || !edge.secondFace())
  {
    return std::nullopt;
  }
  const auto fAIdx = edge.firstFace()->payload();
  const auto fBIdx = edge.secondFace()->payload();
  if (!fAIdx || !fBIdx)
  {
    return std::nullopt;
  }
  const vm::vec3d nA = origBrush.face(*fAIdx).normal();
  const vm::vec3d nB = origBrush.face(*fBIdx).normal();
  if (vm::dot(nA, nB) > 0.999)
  {
    return std::nullopt; // near-coplanar edge
  }
  const vm::segment3d edgeSeg = edge.segment();
  const vm::vec3d edgeVec = edgeSeg.end() - edgeSeg.start();
  const vm::vec3d bisectorSum = nA + nB;
  const vm::vec3d perpDiff = nB - nA;
  if (
    vm::is_zero(edgeVec, 1e-6) || vm::is_zero(bisectorSum, 1e-6)
    || vm::is_zero(perpDiff, 1e-6))
  {
    return std::nullopt;
  }
  const vm::vec3d uBisector = vm::normalize(bisectorSum);
  const vm::vec3d uPerp = vm::normalize(perpDiff);
  const double cosPhi = std::clamp(
    std::sqrt(std::max(1e-4, 0.5 * (1.0 + vm::dot(nA, nB)))), 0.05, 0.999);
  const double sinPhi = std::sqrt(std::max(1e-4, 1.0 - cosPhi * cosPhi));
  const double phi = std::acos(cosPhi);

  return BevelEdgeSpec{
    edgeSeg,
    edge.center(),
    edgeVec,
    uBisector,
    uPerp,
    cosPhi,
    sinPhi,
    phi};
}

std::vector<BevelEdgeSpec> collectBevelEdgeSpecs(
  const Brush& origBrush, const std::vector<vm::segment3d>& selectedEdges)
{
  std::vector<BevelEdgeSpec> specs;
  specs.reserve(selectedEdges.size());

  for (const auto& seg : selectedEdges)
  {
    const BrushEdge* edge = findMatchingEdge(origBrush, seg);
    if (!edge)
    {
      continue;
    }
    if (auto spec = makeBevelEdgeSpec(origBrush, *edge))
    {
      specs.push_back(std::move(*spec));
    }
  }

  return specs;
}

double brushVolume(const Brush& brush)
{
  if (!brush.closed() || brush.faceCount() < 4u)
  {
    return 0.0;
  }

  const vm::vec3d origin = brush.bounds().center();
  double signedVol6 = 0.0;
  for (const auto& face : brush.faces())
  {
    const auto* geom = face.geometry();
    if (!geom || geom->vertexCount() < 3u)
    {
      continue;
    }
    const auto& boundary = geom->boundary();
    const auto* first = boundary.front();
    if (!first)
    {
      continue;
    }
    const vm::vec3d p0 = first->origin()->position() - origin;
    const auto* cur = first->next();
    while (cur && cur->next() && cur->next() != first)
    {
      const vm::vec3d p1 = cur->origin()->position() - origin;
      const vm::vec3d p2 = cur->next()->origin()->position() - origin;
      signedVol6 += vm::dot(p0, vm::cross(p1, p2));
      cur = cur->next();
    }
  }
  return std::abs(signedVol6) / 6.0;
}

bool brushRetainsOriginalBevelEdgeOrCorner(
  const Brush& brush, const std::vector<BevelEdgeSpec>& specs, const double effRadius)
{
  for (const auto& es : specs)
  {
    const double minCutDepth = effRadius * (1.0 - es.cosPhi) / es.sinPhi;
    const double eps = std::clamp(0.25 * minCutDepth, 1e-3, 0.05);
    if (
      brush.hasEdge(es.segment, eps) || brush.hasVertex(es.segment.start(), eps)
      || brush.hasVertex(es.segment.end(), eps))
    {
      return true;
    }
  }
  return false;
}

Result<BrushFace> makeFaceFromEdgePoints(
  const vm::vec3d& p0,
  const vm::vec3d& p1,
  const vm::vec3d& edgeVec,
  const vm::vec3d& outwardNormal,
  const std::vector<BrushFace>& attributeSourceFaces,
  const MapFormat mapFormat)
{
  const vm::vec3d n = vm::normalize(outwardNormal);
  const auto* src = findClosestFaceByNormal(attributeSourceFaces, n);
  const std::string mat = src ? src->materialName() : BrushFace::NoMaterialName;

  return BrushFace::create(
           p0, p1, p0 + edgeVec, mat, UvAttributes{}, SurfaceAttributes{}, mapFormat)
         | kdl::transform([&](BrushFace clipFace) {
             if (vm::dot(clipFace.normal(), n) < 0.0)
             {
               clipFace.invert();
             }
             if (src)
             {
               clipFace.copyAttributes(*src);
             }
             return clipFace;
           });
}

struct SnappedProfilePoint
{
  vm::vec3d pos3d;
  vm::vec2d pos2d;
};

std::vector<SnappedProfilePoint> buildSnappedBevelChain(
  const BevelEdgeSpec& es, const int segs, const double effRadius, const double step)
{
  const vm::vec3d refPoint = es.segment.start();
  const auto projectSnapped = [&](const vm::vec3d& pt3d) {
    const vm::vec3d snapped = snapPoint(pt3d, step);
    const vm::vec3d rel = snapped - refPoint;
    return SnappedProfilePoint{
      snapped, vm::vec2d{vm::dot(rel, es.uPerp), vm::dot(rel, es.uBisector)}};
  };

  const double dCenter = effRadius / es.sinPhi;
  const double rArc = effRadius * (es.cosPhi / es.sinPhi);
  const vm::vec3d arcCenter = refPoint - es.uBisector * dCenter;

  // Endpoints sit at exact setback effRadius along faces A and B.
  const vm::vec3d pStart3d =
    refPoint - es.uPerp * (effRadius * es.cosPhi) - es.uBisector * (effRadius * es.sinPhi);
  const vm::vec3d pEnd3d =
    refPoint + es.uPerp * (effRadius * es.cosPhi) - es.uBisector * (effRadius * es.sinPhi);

  const SnappedProfilePoint pStart = projectSnapped(pStart3d);
  const SnappedProfilePoint pEnd = projectSnapped(pEnd3d);

  if (
    vm::distance(pStart.pos2d, pEnd.pos2d) <= 1e-4
    || pEnd.pos2d.x() <= pStart.pos2d.x() + 1e-4)
  {
    return {};
  }

  const vm::vec2d nA2d{-es.sinPhi, es.cosPhi};
  const vm::vec2d nB2d{es.sinPhi, es.cosPhi};
  const double turnEps = 1e-5 * step * step;

  std::vector<SnappedProfilePoint> interior;
  if (segs > 1)
  {
    interior.reserve(static_cast<size_t>(segs - 1));
    for (int k = 1; k < segs; ++k)
    {
      // Exact symmetric angle: (2*k - segs) negates bit-for-bit across the bisector,
      // avoiding half-grid rounding tie asymmetry between the two sides of the bevel.
      const double angle =
        es.phi * static_cast<double>(2 * k - segs) / static_cast<double>(segs);
      const vm::vec3d pt3d =
        arcCenter
        + (es.uBisector * std::cos(angle) + es.uPerp * std::sin(angle)) * rArc;
      const SnappedProfilePoint sp = projectSnapped(pt3d);

      // Keep only interior points strictly inside both adjacent faces and strictly
      // outward from the baseline chord pStart -> pEnd.
      if (
        vm::dot(sp.pos2d, nA2d) >= -1e-4 || vm::dot(sp.pos2d, nB2d) >= -1e-4
        || sp.pos2d.x() <= pStart.pos2d.x() + 1e-4
        || sp.pos2d.x() >= pEnd.pos2d.x() - 1e-4)
      {
        continue;
      }

      const vm::vec2d a = pStart.pos2d;
      const vm::vec2d b = sp.pos2d;
      const vm::vec2d c = pEnd.pos2d;
      const double baseCross =
        (b.x() - a.x()) * (c.y() - a.y()) - (b.y() - a.y()) * (c.x() - a.x());
      if (baseCross >= -turnEps)
      {
        continue;
      }

      interior.push_back(sp);
    }
  }

  std::sort(
    interior.begin(),
    interior.end(),
    [](const SnappedProfilePoint& lhs, const SnappedProfilePoint& rhs) {
      if (lhs.pos2d.x() != rhs.pos2d.x())
      {
        return lhs.pos2d.x() < rhs.pos2d.x();
      }
      return lhs.pos2d.y() > rhs.pos2d.y();
    });

  // Deduplicate points at the same x2, keeping the most outward (largest y2).
  std::vector<SnappedProfilePoint> deduped;
  deduped.reserve(interior.size());
  for (const auto& pt : interior)
  {
    if (!deduped.empty() && std::abs(deduped.back().pos2d.x() - pt.pos2d.x()) <= 1e-5)
    {
      if (pt.pos2d.y() > deduped.back().pos2d.y())
      {
        deduped.back() = pt;
      }
      continue;
    }
    deduped.push_back(pt);
  }

  // Strictly convex upper chain from pStart through deduped to pEnd, removing
  // collinear and concave snapped points.
  std::vector<SnappedProfilePoint> hull;
  hull.reserve(deduped.size() + 2u);
  hull.push_back(pStart);

  const auto pushHullPoint = [&](const SnappedProfilePoint& pt) {
    while (hull.size() >= 2u)
    {
      const vm::vec2d a = hull[hull.size() - 2u].pos2d;
      const vm::vec2d b = hull[hull.size() - 1u].pos2d;
      const vm::vec2d c = pt.pos2d;
      const double cross =
        (b.x() - a.x()) * (c.y() - a.y()) - (b.y() - a.y()) * (c.x() - a.x());
      if (cross >= -turnEps)
      {
        hull.pop_back();
      }
      else
      {
        break;
      }
    }
    hull.push_back(pt);
  };

  for (const auto& pt : deduped)
  {
    pushHullPoint(pt);
  }
  pushHullPoint(pEnd);

  if (hull.size() < 2u)
  {
    return {};
  }

  // Verify every cut plane strictly removes the original edge at (0, 0).
  for (size_t i = 0u; i + 1u < hull.size(); ++i)
  {
    const vm::vec2d d2 = hull[i + 1u].pos2d - hull[i].pos2d;
    const double len = vm::length(d2);
    if (!std::isfinite(len) || len <= 1e-4)
    {
      return {};
    }
    const vm::vec2d n2 = vm::vec2d{-d2.y(), d2.x()} / len;
    if (vm::dot(-hull[i].pos2d, n2) <= 1e-4)
    {
      return {};
    }
  }

  return hull;
}

std::vector<SnappedProfilePoint> bestSnappedBevelChain(
  const BevelEdgeSpec& es, const int reqSegs, const double effRadius, const double step)
{
  std::vector<SnappedProfilePoint> bestChain;
  size_t bestFacetCount = 0u;

  for (int trySegs = 1; trySegs <= reqSegs; ++trySegs)
  {
    auto chain = buildSnappedBevelChain(es, trySegs, effRadius, step);
    if (chain.size() >= 2u)
    {
      const size_t facetCount = chain.size() - 1u;
      if (facetCount > bestFacetCount)
      {
        bestFacetCount = facetCount;
        bestChain = std::move(chain);
      }
    }
  }

  return bestChain;
}

Result<Brush> clipBrushWithSnappedChains(
  const Brush& origBrush,
  const std::vector<BevelEdgeSpec>& specs,
  const std::vector<std::vector<SnappedProfilePoint>>& chains,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds)
{
  Brush working = origBrush;
  for (size_t eIdx = 0u; eIdx < specs.size(); ++eIdx)
  {
    const auto& es = specs[eIdx];
    const auto& chain = chains[eIdx];
    for (size_t i = 0u; i + 1u < chain.size(); ++i)
    {
      const vm::vec2d d2 = chain[i + 1u].pos2d - chain[i].pos2d;
      const vm::vec2d n2 = vm::normalize(vm::vec2d{-d2.y(), d2.x()});
      const vm::vec3d planeN =
        vm::normalize(es.uPerp * n2.x() + es.uBisector * n2.y());

      auto faceRes = makeFaceFromEdgePoints(
        chain[i].pos3d,
        chain[i + 1u].pos3d,
        es.edgeVec,
        planeN,
        origBrush.faces(),
        mapFormat);
      if (faceRes.is_error())
      {
        return Error{"Could not create snapped bevel face"};
      }
      auto clipRes = working.clip(worldBounds, std::move(faceRes).value());
      if (clipRes.is_error())
      {
        return Error{"Bevel would collapse brush"};
      }
    }
  }
  return working;
}

int countBuiltBevelSegments(
  const Brush& origBrush,
  const Brush& beveledBrush,
  const size_t beveledEdgeCount,
  const int trySegs)
{
  size_t newFaceCount = 0u;
  for (const auto& newFace : beveledBrush.faces())
  {
    const vm::vec3d n = newFace.normal();
    bool matchesOrig = false;
    for (const auto& origFace : origBrush.faces())
    {
      if (vm::dot(n, origFace.normal()) > 0.99999)
      {
        matchesOrig = true;
        break;
      }
    }
    if (!matchesOrig)
    {
      ++newFaceCount;
    }
  }

  if (newFaceCount == 0u || beveledEdgeCount == 0u)
  {
    return std::clamp(trySegs, 1, 16);
  }
  const int perEdge = static_cast<int>(
    std::round(static_cast<double>(newFaceCount) / static_cast<double>(beveledEdgeCount)));
  return std::clamp(perEdge, 1, trySegs);
}

Result<Brush> clipBrushWithBevelProfile(
  const Brush& origBrush,
  const std::vector<BevelEdgeSpec>& specs,
  const int segs,
  const double effRadius,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds)
{
  Brush working = origBrush;
  for (const auto& es : specs)
  {
    const double dCenter = effRadius / es.sinPhi;
    const double rArc = effRadius * (es.cosPhi / es.sinPhi);
    const vm::vec3d arcCenter = es.midpoint - es.uBisector * dCenter;
    // Inscribed chord planes pass through consecutive points ON the circular arc,
    // with the first and last points exactly at setback effRadius on both faces.
    const double chordDist = rArc * std::cos(es.phi / static_cast<double>(segs));

    for (int k = 0; k < segs; ++k)
    {
      const double t = (static_cast<double>(k) + 0.5) / static_cast<double>(segs);
      const double angle = (2.0 * t - 1.0) * es.phi;
      const vm::vec3d planeN =
        vm::normalize(es.uBisector * std::cos(angle) + es.uPerp * std::sin(angle));
      const vm::vec3d planePt = arcCenter + planeN * chordDist;

      auto faceRes = makePlaneClipFace(planePt, planeN, origBrush.faces(), mapFormat);
      if (faceRes.is_error())
      {
        return Error{"Could not create bevel face"};
      }
      auto clipRes = working.clip(worldBounds, std::move(faceRes).value());
      if (clipRes.is_error())
      {
        return Error{"Bevel would collapse brush"};
      }
    }
  }
  return working;
}

Result<BevelBrushResult> bevelBrushEdgesWithSpecs(
  const Brush& origBrush,
  const std::vector<BevelEdgeSpec>& specs,
  const double origVol,
  const int segments,
  const double effRadius,
  const bool snapProfile,
  const double step,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds)
{
  const int reqSegs = std::clamp(segments, 1, 16);
  if (specs.empty())
  {
    return Error{"No matching brush edges selected"};
  }

  if (!snapProfile)
  {
    auto clipRes = clipBrushWithBevelProfile(
      origBrush, specs, reqSegs, effRadius, mapFormat, worldBounds);
    if (clipRes.is_error())
    {
      return Error{"Bevel would collapse brush"};
    }
    Brush working = std::move(clipRes).value();
    if (
      !working.closed() || working.faceCount() < 4u
      || brushRetainsOriginalBevelEdgeOrCorner(working, specs, effRadius)
      || (origVol - brushVolume(working)) <= 1e-3)
    {
      return Error{"Bevel produces no geometry change"};
    }
    const int usedSegs =
      countBuiltBevelSegments(origBrush, working, specs.size(), reqSegs);
    return BevelBrushResult{std::move(working), usedSegs, effRadius};
  }

  // With grid snapping enabled, snap each edge's 2D cross-section profile once into a
  // strictly convex chain and cut with planes through consecutive snapped points (no
  // post-clip snapVertices pass), choosing the chain <= reqSegs with the most facets.
  std::vector<std::vector<SnappedProfilePoint>> chains;
  chains.reserve(specs.size());
  int maxChainFacets = 1;
  for (const auto& es : specs)
  {
    auto chain = bestSnappedBevelChain(es, reqSegs, effRadius, step);
    if (chain.size() < 2u)
    {
      return Error{"Bevel cannot snap cleanly to grid"};
    }
    maxChainFacets =
      std::max(maxChainFacets, static_cast<int>(chain.size() - 1u));
    chains.push_back(std::move(chain));
  }

  auto clipRes =
    clipBrushWithSnappedChains(origBrush, specs, chains, mapFormat, worldBounds);
  if (clipRes.is_error())
  {
    return Error{"Bevel would collapse brush"};
  }

  Brush working = std::move(clipRes).value();
  if (
    !working.closed() || working.faceCount() < 4u
    || brushRetainsOriginalBevelEdgeOrCorner(working, specs, effRadius)
    || (origVol - brushVolume(working)) <= 1e-3)
  {
    return Error{"Bevel cannot snap cleanly to grid"};
  }

  const int usedSegs =
    countBuiltBevelSegments(origBrush, working, specs.size(), maxChainFacets);
  return BevelBrushResult{std::move(working), usedSegs, effRadius};
}

Result<BevelBrushResult> bevelBrushEdgesImpl(
  const Brush& origBrush,
  const std::vector<vm::segment3d>& selectedEdges,
  const int segments,
  const double effRadius,
  const bool snapProfile,
  const double step,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds)
{
  const auto specs = collectBevelEdgeSpecs(origBrush, selectedEdges);
  if (specs.empty())
  {
    return Error{"No matching brush edges selected"};
  }
  return bevelBrushEdgesWithSpecs(
    origBrush,
    specs,
    brushVolume(origBrush),
    segments,
    effRadius,
    snapProfile,
    step,
    mapFormat,
    worldBounds);
}

} // namespace

Result<BevelBrushResult> bevelBrushEdgesDetailed(
  const Brush& origBrush,
  const std::vector<vm::segment3d>& selectedEdges,
  const int segments,
  const double radius,
  const bool snapToGrid,
  const double gridStep,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  const bool /*uvLock*/)
{
  if (!std::isfinite(radius))
  {
    return Error{"Invalid bevel radius"};
  }
  const double step = std::max(1e-3, gridStep);
  const double effRadius =
    snapToGrid ? std::max(step, std::round(radius / step) * step) : std::max(0.5, radius);

  return bevelBrushEdgesImpl(
    origBrush,
    selectedEdges,
    segments,
    effRadius,
    snapToGrid,
    step,
    mapFormat,
    worldBounds);
}

Result<Brush> bevelBrushEdges(
  const Brush& origBrush,
  const std::vector<vm::segment3d>& selectedEdges,
  const int segments,
  const double radius,
  const bool snapToGrid,
  const double gridStep,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  const bool uvLock)
{
  return bevelBrushEdgesDetailed(
           origBrush,
           selectedEdges,
           segments,
           radius,
           snapToGrid,
           gridStep,
           mapFormat,
           worldBounds,
           uvLock)
         | kdl::transform([](BevelBrushResult res) { return std::move(res.brush); });
}

double maxSafeBevelRadiusForBrush(const Brush& brush, const double minRemainingEdge)
{
  if (!brush.closed() || brush.faceCount() < 4u)
  {
    return 0.0;
  }

  const double minEdge = std::max(0.25, minRemainingEdge);
  double maxSafeR = std::numeric_limits<double>::max();

  for (const auto& face : brush.faces())
  {
    if (!face.geometry())
    {
      return 0.0;
    }
    const auto verts3d = face.vertexPositions();
    if (verts3d.size() < 3u)
    {
      return 0.0;
    }

    const vm::vec3d n = vm::normalize(face.normal());
    const vm::vec3d ref =
      std::abs(n.z()) < 0.9 ? vm::vec3d{0, 0, 1} : vm::vec3d{1, 0, 0};
    const vm::vec3d u = vm::normalize(vm::cross(ref, n));
    const vm::vec3d v = vm::normalize(vm::cross(n, u));
    const vm::vec3d origin = verts3d[0];

    std::vector<vm::vec2d> poly;
    poly.reserve(verts3d.size());
    for (const auto& p : verts3d)
    {
      const vm::vec3d rel = p - origin;
      poly.emplace_back(vm::dot(rel, u), vm::dot(rel, v));
    }

    const double signedArea = polygonArea2D(poly);
    if (!std::isfinite(signedArea) || std::abs(signedArea) < 1e-4)
    {
      return 0.0;
    }
    if (signedArea < 0.0)
    {
      std::reverse(poly.begin(), poly.end());
    }

    const size_t m = poly.size();
    std::vector<vm::vec2d> edgeDirs(m);
    std::vector<vm::vec2d> inwardNormals(m);
    std::vector<double> edgeLengths(m, 0.0);
    for (size_t i = 0u; i < m; ++i)
    {
      const vm::vec2d d = poly[(i + 1u) % m] - poly[i];
      const double len = vm::length(d);
      if (!std::isfinite(len) || len <= 1e-6)
      {
        return 0.0;
      }
      edgeLengths[i] = len;
      edgeDirs[i] = d / len;
      inwardNormals[i] = vm::vec2d{-edgeDirs[i].y(), edgeDirs[i].x()};
    }

    std::vector<double> cotHalfAngle(m, 0.0);
    for (size_t i = 0u; i < m; ++i)
    {
      const vm::vec2d ePrev = -edgeDirs[(i + m - 1u) % m];
      const vm::vec2d eNext = edgeDirs[i];
      const double cosAlpha = std::clamp(vm::dot(ePrev, eNext), -0.999999, 0.999999);
      cotHalfAngle[i] = std::sqrt((1.0 + cosAlpha) / (1.0 - cosAlpha));
    }

    double faceHi = std::numeric_limits<double>::max();
    for (size_t i = 0u; i < m; ++i)
    {
      const double denom = cotHalfAngle[i] + cotHalfAngle[(i + 1u) % m];
      if (denom > 1e-6)
      {
        const double rEdge = std::max(0.0, edgeLengths[i] - minEdge) / denom;
        faceHi = std::min(faceHi, rEdge);
      }
    }

    if (!std::isfinite(faceHi) || faceHi <= 0.0)
    {
      return 0.0;
    }

    double faceMaxR = faceHi;
    if (!insetFacePolygonValid(poly, inwardNormals, faceHi, minEdge))
    {
      double lo = 0.0;
      double hi = faceHi;
      for (int iter = 0; iter < 18; ++iter)
      {
        const double mid = 0.5 * (lo + hi);
        if (insetFacePolygonValid(poly, inwardNormals, mid, minEdge))
        {
          lo = mid;
        }
        else
        {
          hi = mid;
        }
      }
      faceMaxR = lo;
    }

    maxSafeR = std::min(maxSafeR, faceMaxR);
    if (maxSafeR <= 0.0)
    {
      return 0.0;
    }
  }

  return std::isfinite(maxSafeR) && maxSafeR < std::numeric_limits<double>::max()
           ? maxSafeR
           : 0.0;
}

BevelAllBrushResult bevelAllBrushEdges(
  const Brush& origBrush,
  const int segments,
  const double requestedRadius,
  const bool snapToGrid,
  const double gridStep,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  const bool /*uvLock*/)
{
  const int reqSegs = std::clamp(segments, 1, 16);
  const double step = std::max(1e-3, gridStep);
  const double minAllowedRadius = snapToGrid ? step : 0.5;

  if (!std::isfinite(requestedRadius) || requestedRadius <= 1e-4)
  {
    return BevelAllBrushResult{std::nullopt, BevelAllBrushStatus::RefusedTooSmall, 0.0, 1};
  }

  std::vector<BevelEdgeSpec> allSpecs;
  allSpecs.reserve(origBrush.edgeCount());
  double minArcPerUnitR = std::numeric_limits<double>::max();

  for (const auto* edge : origBrush.edges())
  {
    if (!edge)
    {
      continue;
    }
    if (auto spec = makeBevelEdgeSpec(origBrush, *edge))
    {
      const double arcPerUnitR = 2.0 * spec->phi * (spec->cosPhi / spec->sinPhi);
      minArcPerUnitR = std::min(minArcPerUnitR, arcPerUnitR);
      allSpecs.push_back(std::move(*spec));
    }
  }

  if (allSpecs.empty())
  {
    return BevelAllBrushResult{std::nullopt, BevelAllBrushStatus::RefusedTooSmall, 0.0, 1};
  }

  const double effectiveRequested =
    snapToGrid ? std::max(step, std::round(requestedRadius / step) * step)
               : std::max(0.5, requestedRadius);
  const double maxSafeR = maxSafeBevelRadiusForBrush(origBrush, 1.0);
  double targetR = std::min(effectiveRequested, maxSafeR);
  if (snapToGrid)
  {
    targetR = std::floor(targetR / step + 1e-6) * step;
  }

  if (targetR < minAllowedRadius - 1e-6)
  {
    return BevelAllBrushResult{std::nullopt, BevelAllBrushStatus::RefusedTooSmall, 0.0, 1};
  }

  // Snap only the bevel radius (not vertices) when snapToGrid is on so that trihedral
  // corners where three bevels meet stay symmetric (including at radius == gridStep on
  // 0..64 and centered cubes) and face cut lines remain on the grid.
  const double minEdgeLen = 0.5;
  const double minFacetWidth = 1.0;
  const double origVol = brushVolume(origBrush);

  double tryRadius = targetR;
  for (int radiusAttempt = 0; radiusAttempt < 4; ++radiusAttempt)
  {
    int maxSegsForRadius = reqSegs;
    if (minArcPerUnitR < std::numeric_limits<double>::max())
    {
      const int widthCap = std::max(
        1, static_cast<int>(std::floor((minArcPerUnitR * tryRadius) / minFacetWidth)));
      maxSegsForRadius = std::min(reqSegs, widthCap);
    }

    int trySegs = std::max(1, maxSegsForRadius);
    while (true)
    {
      auto res = bevelBrushEdgesWithSpecs(
        origBrush,
        allSpecs,
        origVol,
        trySegs,
        tryRadius,
        false,
        step,
        mapFormat,
        worldBounds);
      if (res.is_success() && !hasSliverGeometry(res.value().brush, minEdgeLen))
      {
        auto built = std::move(res).value();
        const bool wasClamped =
          (built.usedRadius < effectiveRequested - 1e-4) || (built.usedSegments < reqSegs);
        return BevelAllBrushResult{
          std::move(built.brush),
          wasClamped ? BevelAllBrushStatus::Clamped : BevelAllBrushStatus::Beveled,
          built.usedRadius,
          built.usedSegments};
      }
      if (trySegs <= 1)
      {
        break;
      }
      trySegs = trySegs > 4 ? trySegs / 2 : trySegs - 1;
    }

    double nextRadius = tryRadius * 0.5;
    if (snapToGrid)
    {
      nextRadius = std::floor(nextRadius / step + 1e-6) * step;
    }
    if (nextRadius < minAllowedRadius - 1e-6 || nextRadius >= tryRadius - 1e-6)
    {
      break;
    }
    tryRadius = nextRadius;
  }

  return BevelAllBrushResult{std::nullopt, BevelAllBrushStatus::RefusedSliver, 0.0, 1};
}

std::vector<Brush> twistBrush(
  const Brush& origBrush,
  const vm::vec3d& rawAxisDir,
  const vm::vec3d& pivot,
  const double minProj,
  const double maxProj,
  const double totalAngle,
  const int slices,
  const bool centered,
  const bool snapToGrid,
  const double gridStep,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds)
{
  if (std::abs(totalAngle) < 1e-4)
  {
    return {origBrush};
  }

  const vm::vec3d axisDir =
    vm::is_zero(rawAxisDir, 1e-6) ? vm::vec3d{0.0, 0.0, 1.0} : vm::normalize(rawAxisDir);

  const double span = std::max(1.0, maxProj - minProj);
  const int requestedSlices = std::clamp(slices, 1, 64);
  int effectiveSlices = requestedSlices;
  if (
    slices > 0
    && std::abs(totalAngle) / static_cast<double>(requestedSlices) > vm::Cd::pi() / 4.0)
  {
    effectiveSlices = std::clamp(
      std::max(
        requestedSlices,
        static_cast<int>(std::ceil(std::abs(totalAngle) / (vm::Cd::pi() / 6.0)))),
      1,
      64);
  }

  const auto slabs =
    sliceBrushAlongAxis(origBrush, axisDir, effectiveSlices, mapFormat, worldBounds);

  std::optional<size_t> cardinalAxis;
  for (size_t ax = 0u; ax < 3u; ++ax)
  {
    if (std::abs(axisDir[ax]) > 0.9999)
    {
      cardinalAxis = ax;
      break;
    }
  }

  const vm::vec3d basisRef =
    std::abs(axisDir.z()) < 0.9 ? vm::vec3d{0.0, 0.0, 1.0} : vm::vec3d{1.0, 0.0, 0.0};
  const vm::vec3d basisU = vm::normalize(vm::cross(basisRef, axisDir));
  const vm::vec3d basisV = vm::normalize(vm::cross(axisDir, basisU));
  const double step = std::max(1e-3, gridStep);

  const auto snapTransverse = [&](const vm::vec3d& raw) -> vm::vec3d {
    if (cardinalAxis)
    {
      vm::vec3d snapped = raw;
      for (size_t k = 0u; k < 3u; ++k)
      {
        if (k != *cardinalAxis)
        {
          snapped[k] = std::round(raw[k] / step) * step;
        }
      }
      return snapped;
    }

    const vm::vec3d rel = raw - pivot;
    const double axial = vm::dot(rel, axisDir);
    const vm::vec3d radial = rel - axisDir * axial;
    const double su = std::round(vm::dot(radial, basisU) / step) * step;
    const double sv = std::round(vm::dot(radial, basisV) / step) * step;
    return pivot + axisDir * axial + basisU * su + basisV * sv;
  };

  const BrushBuilder builder{mapFormat, worldBounds};
  const std::string defaultMat =
    origBrush.faceCount() > 0u ? origBrush.face(0u).materialName()
                               : BrushFace::NoMaterialName;

  std::vector<Brush> result;
  result.reserve(slabs.size());
  for (const auto& slab : slabs)
  {
    std::vector<vm::vec3d> unsnappedPts;
    std::vector<vm::vec3d> pts;
    unsnappedPts.reserve(slab.vertexCount());
    pts.reserve(slab.vertexCount());
    double midProj = 0.0;
    for (const auto* v : slab.vertices())
    {
      midProj += vm::dot(v->position(), axisDir);
      const vm::vec3d raw =
        twistPoint(v->position(), axisDir, pivot, minProj, span, totalAngle, centered);
      unsnappedPts.push_back(raw);
      pts.push_back(snapToGrid ? snapTransverse(raw) : raw);
    }
    if (slab.vertexCount() > 0u)
    {
      midProj /= static_cast<double>(slab.vertexCount());
    }
    const double midT = std::clamp((midProj - minProj) / span, 0.0, 1.0);
    const double midAng = centered ? totalAngle * (midT - 0.5) : totalAngle * midT;
    const vm::mat4x4d invRot = vm::rotation_matrix(axisDir, -midAng);

    auto built = builder.createBrush(pts, defaultMat);
    if (built.is_error() && snapToGrid)
    {
      built = builder.createBrush(unsnappedPts, defaultMat);
    }
    if (built.is_error())
    {
      continue;
    }

    auto newBrush = std::move(built.value());
    copyBestRotatedFaceAttributes(newBrush, origBrush, invRot);
    result.push_back(std::move(newBrush));
  }

  return result;
}

std::vector<Brush> twistBrush(
  const Brush& origBrush,
  const size_t axisIdx,
  const vm::vec3d& pivot,
  const double minProj,
  const double maxProj,
  const double totalAngle,
  const int slices,
  const bool centered,
  const bool snapToGrid,
  const double gridStep,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds)
{
  const size_t ax = std::min<size_t>(axisIdx, 2u);
  vm::vec3d axisDir{0.0, 0.0, 0.0};
  axisDir[ax] = 1.0;
  return twistBrush(
    origBrush,
    axisDir,
    pivot,
    minProj,
    maxProj,
    totalAngle,
    slices,
    centered,
    snapToGrid,
    gridStep,
    mapFormat,
    worldBounds);
}

std::vector<Brush> bendBrush(
  const Brush& origBrush,
  const BendSpec& spec,
  const int slices,
  const bool snapToGrid,
  const double gridStep,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds)
{
  if (std::abs(spec.totalAngle) < 1e-4)
  {
    return {origBrush};
  }

  const vm::vec3d spineDir =
    vm::is_zero(spec.spineAxis, 1e-6) ? vm::vec3d{1.0, 0.0, 0.0} : vm::normalize(spec.spineAxis);
  const vm::vec3d bendDir =
    vm::is_zero(spec.bendDir, 1e-6) ? vm::vec3d{0.0, 0.0, 1.0} : vm::normalize(spec.bendDir);
  const vm::vec3d hingeRaw = vm::cross(spineDir, bendDir);
  const vm::vec3d hingeAxis =
    vm::is_zero(hingeRaw, 1e-6) ? spec.hingeAxis : vm::normalize(hingeRaw);

  const auto slabs =
    sliceBrushAlongAxis(origBrush, spineDir, std::clamp(slices, 1, 64), mapFormat, worldBounds);

  const BrushBuilder builder{mapFormat, worldBounds};
  const std::string defaultMat =
    origBrush.faceCount() > 0u ? origBrush.face(0u).materialName()
                               : BrushFace::NoMaterialName;
  const double span = std::max(1.0, spec.spanLength);

  std::vector<Brush> result;
  result.reserve(slabs.size());
  for (const auto& slab : slabs)
  {
    std::vector<vm::vec3d> unsnappedPts;
    std::vector<vm::vec3d> pts;
    unsnappedPts.reserve(slab.vertexCount());
    pts.reserve(slab.vertexCount());
    double midProj = 0.0;
    for (const auto* v : slab.vertices())
    {
      midProj += vm::dot(v->position() - spec.anchor, spineDir);
      const vm::vec3d raw = evaluateCantileverBendPoint(spec, v->position());
      unsnappedPts.push_back(raw);
      pts.push_back(snapToGrid ? snapPoint(raw, gridStep) : raw);
    }
    if (slab.vertexCount() > 0u)
    {
      midProj /= static_cast<double>(slab.vertexCount());
    }
    const double sMid = std::clamp(midProj / span, 0.0, 1.0);
    const double thetaMid = spec.totalAngle * (2.0 * sMid - sMid * sMid);
    const vm::mat4x4d invRot = vm::rotation_matrix(hingeAxis, -thetaMid);

    auto built = builder.createBrush(pts, defaultMat);
    if (built.is_error() && snapToGrid)
    {
      built = builder.createBrush(unsnappedPts, defaultMat);
    }
    if (built.is_error())
    {
      return {};
    }

    auto newBrush = std::move(built.value());
    copyBestRotatedFaceAttributes(newBrush, origBrush, invRot);
    result.push_back(std::move(newBrush));
  }

  return result;
}

Result<Brush> buildDisconnectedExtrudedBrush(
  const Brush& origBrush,
  const size_t faceIndex,
  const vm::vec3d& delta,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds)
{
  if (faceIndex >= origBrush.faceCount())
  {
    return Error{"Face index out of range"};
  }

  const auto& face = origBrush.face(faceIndex);
  const double normalMove = vm::dot(face.normal(), delta);
  if (std::abs(normalMove) < 0.5)
  {
    return Error{"Extrude distance is too small"};
  }

  const vm::vec3d parallelDelta = face.normal() * normalMove;
  std::vector<vm::vec3d> points;
  points.reserve(face.vertexCount() * 2u);
  for (const auto* v : face.vertices())
  {
    points.push_back(v->position());
  }
  for (const auto* v : face.vertices())
  {
    points.push_back(v->position() + parallelDelta);
  }

  const BrushBuilder builder{mapFormat, worldBounds};
  return builder.createBrush(points, face.materialName())
         | kdl::transform([&](Brush newBrush) {
             newBrush.cloneFaceAttributesFrom(origBrush);
             if (const auto capIdx = newBrush.findFace(face.normal()))
             {
               newBrush.face(*capIdx).copyAttributes(face);
             }
             if (const auto baseIdx = newBrush.findFace(-face.normal()))
             {
               newBrush.face(*baseIdx).copyAttributes(face);
             }
             return newBrush;
           });
}

} // namespace tb::mdl

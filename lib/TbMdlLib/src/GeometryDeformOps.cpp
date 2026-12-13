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

} // namespace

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
  const int segs = std::clamp(segments, 1, 16);
  const double step = std::max(1e-3, gridStep);
  const double effRadius =
    snapToGrid ? std::max(step, std::round(radius / step) * step) : std::max(0.5, radius);

  struct EdgeSpec
  {
    vm::vec3d midpoint;
    vm::vec3d nA;
    vm::vec3d nB;
  };
  std::vector<EdgeSpec> specs;

  for (const auto& seg : selectedEdges)
  {
    const BrushEdge* edge = findMatchingEdge(origBrush, seg);
    if (!edge || !edge->firstFace() || !edge->secondFace())
    {
      continue;
    }
    const auto fAIdx = edge->firstFace()->payload();
    const auto fBIdx = edge->secondFace()->payload();
    if (!fAIdx || !fBIdx)
    {
      continue;
    }
    const vm::vec3d nA = origBrush.face(*fAIdx).normal();
    const vm::vec3d nB = origBrush.face(*fBIdx).normal();
    if (vm::dot(nA, nB) > 0.999)
    {
      continue; // near-coplanar edge
    }
    specs.push_back(EdgeSpec{edge->center(), nA, nB});
  }

  if (specs.empty())
  {
    return Error{"No matching brush edges selected"};
  }

  Brush working = origBrush;
  for (const auto& es : specs)
  {
    const vm::vec3d bisectorSum = es.nA + es.nB;
    if (vm::is_zero(bisectorSum, 1e-6))
    {
      continue;
    }
    const vm::vec3d uBisector = vm::normalize(bisectorSum);
    const vm::vec3d uPerp = vm::normalize(es.nB - es.nA);

    const double cosPhi =
      std::clamp(std::sqrt(std::max(1e-4, 0.5 * (1.0 + vm::dot(es.nA, es.nB)))), 0.05, 0.999);
    const double sinPhi = std::sqrt(std::max(1e-4, 1.0 - cosPhi * cosPhi));
    const double phi = std::acos(cosPhi);

    if (segs == 1)
    {
      // Cut back by effRadius along both adjacent faces (consistent with segs > 1)
      const vm::vec3d pt = es.midpoint - uBisector * (effRadius * sinPhi);
      auto faceRes = makePlaneClipFace(pt, uBisector, origBrush.faces(), mapFormat);
      if (faceRes.is_error())
      {
        return Error{"Could not create bevel face"};
      }
      auto clipRes = working.clip(worldBounds, std::move(faceRes.value()));
      if (clipRes.is_error())
      {
        return Error{"Bevel would collapse brush"};
      }
    }
    else
    {
      const double dCenter = effRadius / sinPhi;
      const double rArc = effRadius * (cosPhi / sinPhi);
      const vm::vec3d arcCenter = es.midpoint - uBisector * dCenter;

      for (int k = 0; k < segs; ++k)
      {
        const double t =
          (static_cast<double>(k) + 0.5) / static_cast<double>(segs);
        const double angle = (2.0 * t - 1.0) * phi;
        const vm::vec3d planeN =
          vm::normalize(uBisector * std::cos(angle) + uPerp * std::sin(angle));
        const vm::vec3d planePt = arcCenter + planeN * rArc;

        auto faceRes = makePlaneClipFace(planePt, planeN, origBrush.faces(), mapFormat);
        if (faceRes.is_error())
        {
          return Error{"Could not create rounded bevel face"};
        }
        auto clipRes = working.clip(worldBounds, std::move(faceRes.value()));
        if (clipRes.is_error())
        {
          return Error{"Rounded bevel would collapse brush"};
        }
      }
    }
  }

  if (snapToGrid && working.canSnapVertices(worldBounds, step))
  {
    Brush snapped = working;
    if (snapped.snapVertices(worldBounds, step, uvLock).is_success() && snapped.faceCount() >= 4u
        && snapped.closed())
    {
      working = std::move(snapped);
    }
  }

  return working;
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

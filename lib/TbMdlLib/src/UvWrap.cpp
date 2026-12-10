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

#include "mdl/UvWrap.h"

#include "base/Macros.h"
#include "gl/Material.h"
#include "gl/Texture.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/UvAttributes.h"

#include "vm/constants.h"
#include "vm/scalar.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>

namespace tb::mdl
{
namespace
{

vm::vec3d snapToCardinal(const vm::vec3d& dir, const bool positiveOnly)
{
  const auto cos15Deg = std::cos(vm::to_radians(15.0));
  constexpr auto cardinals = std::array<vm::vec3d, 3>{
    vm::vec3d{1.0, 0.0, 0.0},
    vm::vec3d{0.0, 1.0, 0.0},
    vm::vec3d{0.0, 0.0, 1.0},
  };

  auto bestAxis = dir;
  auto bestDot = cos15Deg;
  for (const auto& cardinal : cardinals)
  {
    const auto d = vm::dot(dir, cardinal);
    if (d > bestDot)
    {
      bestDot = d;
      bestAxis = cardinal;
    }
    if (!positiveOnly && -d > bestDot)
    {
      bestDot = -d;
      bestAxis = -cardinal;
    }
  }
  return bestAxis;
}

void buildOrthonormalFrame(UvWrapContext& ctx)
{
  if (vm::is_equal(ctx.axis, vm::vec3d{0.0, 0.0, 1.0}, 1e-6))
  {
    ctx.axis = vm::vec3d{0.0, 0.0, 1.0};
    ctx.tangent1 = vm::vec3d{1.0, 0.0, 0.0};
    ctx.tangent2 = vm::vec3d{0.0, 1.0, 0.0};
    return;
  }
  if (vm::is_equal(ctx.axis, vm::vec3d{1.0, 0.0, 0.0}, 1e-6))
  {
    ctx.axis = vm::vec3d{1.0, 0.0, 0.0};
    ctx.tangent1 = vm::vec3d{0.0, 1.0, 0.0};
    ctx.tangent2 = vm::vec3d{0.0, 0.0, 1.0};
    return;
  }
  if (vm::is_equal(ctx.axis, vm::vec3d{0.0, 1.0, 0.0}, 1e-6))
  {
    ctx.axis = vm::vec3d{0.0, 1.0, 0.0};
    ctx.tangent1 = vm::vec3d{0.0, 0.0, 1.0};
    ctx.tangent2 = vm::vec3d{1.0, 0.0, 0.0};
    return;
  }

  ctx.axis = vm::normalize(ctx.axis);
  const auto ax = std::abs(ctx.axis.x());
  const auto ay = std::abs(ctx.axis.y());
  const auto az = std::abs(ctx.axis.z());
  const auto ref = (ax <= ay && ax <= az) ? vm::vec3d{1.0, 0.0, 0.0}
                 : (ay <= az)             ? vm::vec3d{0.0, 1.0, 0.0}
                                          : vm::vec3d{0.0, 0.0, 1.0};

  ctx.tangent1 = vm::normalize(vm::cross(ref, ctx.axis));
  ctx.tangent2 = vm::normalize(vm::cross(ctx.axis, ctx.tangent1));
}

vm::vec2f sanitizeScale(const vm::vec2f& scale)
{
  return vm::vec2f{
    (!vm::is_finite(scale.x()) || vm::is_zero(scale.x(), vm::Cf::almost_zero()))
      ? 1.0f
      : scale.x(),
    (!vm::is_finite(scale.y()) || vm::is_zero(scale.y(), vm::Cf::almost_zero()))
      ? 1.0f
      : scale.y(),
  };
}

double computeRadialDistance(
  const vm::vec3d& point, const vm::vec3d& center, const vm::vec3d& axis)
{
  const auto rel = point - center;
  const auto perp = rel - vm::dot(rel, axis) * axis;
  return vm::length(perp);
}

double computeTheta(const vm::vec3d& rel, const UvWrapContext& ctx)
{
  auto theta = std::atan2(vm::dot(rel, ctx.tangent2), vm::dot(rel, ctx.tangent1));
  if (theta < 0.0)
  {
    theta += vm::Cd::two_pi();
  }
  return theta;
}

vm::vec3d computeCylindricalRefPoint(const BrushFace& face, const UvWrapContext& ctx)
{
  auto faceMaxR = 0.0;
  for (const auto* vertex : face.vertices())
  {
    faceMaxR =
      std::max(faceMaxR, computeRadialDistance(vertex->position(), ctx.center, ctx.axis));
  }

  if (faceMaxR <= 1e-6)
  {
    return face.center();
  }

  const auto threshold = 0.5 * faceMaxR;
  auto sum = vm::vec3d::zero();
  size_t count = 0u;
  for (const auto* vertex : face.vertices())
  {
    const auto& pos = vertex->position();
    if (computeRadialDistance(pos, ctx.center, ctx.axis) >= threshold)
    {
      sum = sum + pos;
      ++count;
    }
  }

  return count > 0u ? (sum / static_cast<double>(count)) : face.center();
}

Result<void> applyAnchoredProjection(
  BrushFace& face,
  const vm::vec3d& uAxis,
  const vm::vec3d& vAxis,
  const vm::vec3d& anchor,
  const vm::vec2f& scale)
{
  const auto offsetX =
    static_cast<float>(-vm::dot(anchor, uAxis) / static_cast<double>(scale.x()));
  const auto offsetY =
    static_cast<float>(-vm::dot(anchor, vAxis) / static_cast<double>(scale.y()));
  const auto normalizedOffset = face.modOffset(vm::vec2f{offsetX, offsetY});

  return face.setParallelUvAxes(
    uAxis,
    vAxis,
    UvAttributes{
      .offset = normalizedOffset,
      .scale = scale,
      .rotation = 0.0f,
    });
}

} // namespace

UvWrapContext computeUvWrapContext(const std::vector<const BrushFace*>& faces)
{
  auto ctx = UvWrapContext{};
  ctx.axis = vm::vec3d{0.0, 0.0, 1.0};
  ctx.tangent1 = vm::vec3d{1.0, 0.0, 0.0};
  ctx.tangent2 = vm::vec3d{0.0, 1.0, 0.0};
  ctx.meanNormal = vm::vec3d{0.0, 0.0, 1.0};

  auto validFaces = std::vector<const BrushFace*>{};
  validFaces.reserve(faces.size());
  for (const auto* face : faces)
  {
    if (face != nullptr && face->geometry() != nullptr && face->vertexCount() >= 3u)
    {
      validFaces.push_back(face);
    }
  }

  if (validFaces.empty())
  {
    return ctx;
  }

  auto bounds = validFaces.front()->bounds();
  auto totalArea = 0.0;
  auto areaWeightedNormalSum = vm::vec3d::zero();
  auto capNormalSum = vm::vec3d::zero();
  auto hasCapFace = false;
  auto hasRefScale = false;
  auto hasRefTexSize = false;

  for (const auto* face : validFaces)
  {
    bounds = vm::merge(bounds, face->bounds());

    if (!hasRefScale)
    {
      const auto scale = face->uvAttributes().scale;
      if (
        vm::is_finite(scale) && !vm::is_zero(scale.x(), vm::Cf::almost_zero())
        && !vm::is_zero(scale.y(), vm::Cf::almost_zero()))
      {
        ctx.referenceScale = scale;
        hasRefScale = true;
      }
    }

    if (!hasRefTexSize && gl::getTexture(face->material()) != nullptr)
    {
      ctx.referenceTextureSize = face->textureSize();
      hasRefTexSize = true;
    }

    const auto area = face->area();
    const auto& n = face->normal();
    totalArea += area;
    areaWeightedNormalSum = areaWeightedNormalSum + area * n;

    if (face->vertexCount() >= 5u)
    {
      hasCapFace = true;
      const auto domIdx = vm::find_abs_max_component(n);
      const auto orientedN = n[domIdx] < 0.0 ? -n : n;
      capNormalSum = capNormalSum + area * orientedN;
    }
  }

  ctx.bounds = bounds;
  ctx.center = bounds.center();

  const auto sumLength = vm::length(areaWeightedNormalSum);
  ctx.meanNormal =
    sumLength >= 1e-6 ? (areaWeightedNormalSum / sumLength) : vm::vec3d{0.0, 0.0, 1.0};

  // 3-step Auto Symmetry Axis Detection:
  // 1. Cap faces (vertexCount >= 5), flipped to positive dominant component
  // 2. Asymmetric normal distribution (cones / domes)
  // 3. Minimum area-weighted normal variance (symmetric cylinders / spheres)
  if (hasCapFace && !vm::is_zero(capNormalSum, 1e-6))
  {
    ctx.axis = snapToCardinal(vm::normalize(capNormalSum), true);
  }
  else if (totalArea > 1e-12 && (sumLength / totalArea) > 0.15)
  {
    ctx.axis = snapToCardinal(areaWeightedNormalSum / sumLength, false);
  }
  else if (totalArea > 1e-12)
  {
    const auto meanN = areaWeightedNormalSum / totalArea;
    auto var = vm::vec3d::zero();
    for (const auto* face : validFaces)
    {
      const auto area = face->area();
      const auto& n = face->normal();
      for (size_t k = 0u; k < 3u; ++k)
      {
        const auto diff = n[k] - meanN[k];
        var[k] += area * diff * diff;
      }
    }
    var = var / totalArea;

    const auto minVar = vm::min(var.x(), var.y(), var.z());
    auto bestIdx = size_t{2u}; // Tie-break to +Z when within 0.02
    if (var.z() - minVar > 0.02)
    {
      bestIdx = (var.x() <= var.y()) ? size_t{0u} : size_t{1u};
    }
    ctx.axis = vm::vec3d::axis(bestIdx);
  }

  buildOrthonormalFrame(ctx);

  struct QuantizedKey
  {
    int64_t x;
    int64_t y;
    int64_t z;

    auto operator<=>(const QuantizedKey&) const = default;
  };

  struct VertexBucket
  {
    double axialSum = 0.0;
    double radialDistSum = 0.0;
    size_t sampleCount = 0u;
    size_t faceCount = 0u;
    size_t lastFaceIdx = std::numeric_limits<size_t>::max();
  };

  auto minAxial = std::numeric_limits<double>::max();
  auto maxAxial = std::numeric_limits<double>::lowest();
  auto maxRadius = 0.0;
  auto sphereRadiusSum = 0.0;
  size_t totalVertexSamples = 0u;
  auto vertexBuckets = std::map<QuantizedKey, VertexBucket>{};

  for (size_t faceIdx = 0u; faceIdx < validFaces.size(); ++faceIdx)
  {
    for (const auto* vertex : validFaces[faceIdx]->vertices())
    {
      const auto& pos = vertex->position();
      const auto rel = pos - ctx.center;
      const auto axial = vm::dot(rel, ctx.axis);
      const auto perp = rel - axial * ctx.axis;
      const auto radialDist = vm::length(perp);
      const auto sphereDist = vm::length(rel);

      minAxial = std::min(minAxial, axial);
      maxAxial = std::max(maxAxial, axial);
      maxRadius = std::max(maxRadius, radialDist);
      sphereRadiusSum += sphereDist;
      ++totalVertexSamples;

      const auto key = QuantizedKey{
        static_cast<int64_t>(std::llround(pos.x() * 100.0)),
        static_cast<int64_t>(std::llround(pos.y() * 100.0)),
        static_cast<int64_t>(std::llround(pos.z() * 100.0)),
      };
      auto& bucket = vertexBuckets[key];
      bucket.axialSum += axial;
      bucket.radialDistSum += radialDist;
      ++bucket.sampleCount;
      if (bucket.lastFaceIdx != faceIdx)
      {
        bucket.lastFaceIdx = faceIdx;
        ++bucket.faceCount;
      }
    }
  }

  ctx.minAxial = minAxial;
  ctx.maxAxial = maxAxial;
  ctx.maxRadius = maxRadius > 1e-6 ? maxRadius : 1.0;
  ctx.avgSphereRadius =
    (totalVertexSamples > 0u && sphereRadiusSum > 1e-6)
      ? (sphereRadiusSum / static_cast<double>(totalVertexSamples))
      : 1.0;

  ctx.hasApex = false;
  ctx.apexAxial = 0.0;
  if ((maxAxial - minAxial) > 1e-2)
  {
    auto bestFaceCount = size_t{0u};
    auto bestIsMaxEnd = false;
    for (const auto& [key, bucket] : vertexBuckets)
    {
      if (bucket.faceCount < 3u || bucket.sampleCount == 0u)
      {
        continue;
      }
      const auto avgRadial =
        bucket.radialDistSum / static_cast<double>(bucket.sampleCount);
      const auto avgAxial = bucket.axialSum / static_cast<double>(bucket.sampleCount);
      const auto nearMin = std::abs(avgAxial - minAxial) < 1e-2;
      const auto nearMax = std::abs(avgAxial - maxAxial) < 1e-2;
      if (avgRadial < 1e-2 && (nearMin || nearMax))
      {
        if (
          !ctx.hasApex || bucket.faceCount > bestFaceCount
          || (bucket.faceCount == bestFaceCount && nearMax && !bestIsMaxEnd))
        {
          ctx.hasApex = true;
          ctx.apexAxial = avgAxial;
          bestFaceCount = bucket.faceCount;
          bestIsMaxEnd = nearMax;
        }
      }
    }
  }

  return ctx;
}

Result<void> applyUvWrap(
  BrushFace& face, const UvWrapContext& ctx, const UvWrapMode mode, const bool seamlessFit)
{
  if (!face.geometry())
  {
    return Error{"Face has no geometry"};
  }

  const auto& N = face.normal();
  const auto baseScale = sanitizeScale(face.uvAttributes().scale);
  const auto texW = gl::getTexture(face.material()) != nullptr
                      ? static_cast<double>(face.textureSize().x())
                      : static_cast<double>(ctx.referenceTextureSize.x());

  switch (mode)
  {
  case UvWrapMode::Cylindrical: {
    const auto radius = std::max(ctx.maxRadius, 1.0);
    const auto circ = 2.0 * vm::Cd::pi() * radius;

    auto uScale = baseScale.x();
    const auto vScale = baseScale.y();
    if (seamlessFit)
    {
      const auto repeats = std::max(
        1.0, std::round(circ / (texW * std::abs(static_cast<double>(baseScale.x())))));
      uScale = std::copysign(static_cast<float>(circ / (repeats * texW)), baseScale.x());
    }

    if (vm::abs(vm::dot(N, ctx.axis)) > 0.96)
    {
      return applyAnchoredProjection(
        face, ctx.tangent1, -ctx.tangent2, ctx.center, baseScale);
    }

    const auto uAxis = vm::normalize(vm::cross(ctx.axis, N));
    const auto vAxis = vm::normalize(vm::cross(uAxis, N));

    const auto refPt = computeCylindricalRefPoint(face, ctx);
    const auto theta = computeTheta(refPt - ctx.center, ctx);
    const auto offsetX = static_cast<float>(
      (theta * radius - vm::dot(refPt, uAxis)) / static_cast<double>(uScale));

    const auto faceCenter = face.center();
    const auto zRef = ctx.hasApex ? ctx.apexAxial : ctx.maxAxial;
    const auto dh = zRef - vm::dot(faceCenter - ctx.center, ctx.axis);
    const auto cosTilt = vm::dot(vAxis, -ctx.axis);
    const auto slantDist = (cosTilt > 0.05) ? (dh / cosTilt) : (-dh);
    const auto offsetY = static_cast<float>(
      (slantDist - vm::dot(faceCenter, vAxis)) / static_cast<double>(vScale));

    const auto normalizedOffset = face.modOffset(vm::vec2f{offsetX, offsetY});
    return face.setParallelUvAxes(
      uAxis,
      vAxis,
      UvAttributes{
        .offset = normalizedOffset,
        .scale = vm::vec2f{uScale, vScale},
        .rotation = 0.0f,
      });
  }
  case UvWrapMode::Spherical: {
    const auto R = std::max(ctx.avgSphereRadius, 1.0);
    const auto circ = 2.0 * vm::Cd::pi() * R;

    auto uScale = baseScale.x();
    const auto vScale = baseScale.y();
    if (seamlessFit)
    {
      const auto repeats = std::max(
        1.0, std::round(circ / (texW * std::abs(static_cast<double>(baseScale.x())))));
      uScale = std::copysign(static_cast<float>(circ / (repeats * texW)), baseScale.x());
    }

    if (vm::abs(vm::dot(N, ctx.axis)) > 0.99)
    {
      return applyAnchoredProjection(
        face, ctx.tangent1, -ctx.tangent2, ctx.center, baseScale);
    }

    const auto uAxis = vm::normalize(vm::cross(ctx.axis, N));
    const auto vAxis = vm::normalize(vm::cross(uAxis, N));

    const auto c = face.center();
    const auto rel = c - ctx.center;
    const auto axial = vm::dot(rel, ctx.axis);
    const auto perp = rel - axial * ctx.axis;
    const auto perpLen = vm::length(perp);
    const auto rRing = std::max(perpLen, 1e-3);

    const auto theta = computeTheta(rel, ctx);
    const auto phi = std::atan2(perpLen, axial);

    const auto offsetX = static_cast<float>(
      (theta * rRing - vm::dot(c, uAxis)) / static_cast<double>(uScale));
    const auto offsetY =
      static_cast<float>((phi * R - vm::dot(c, vAxis)) / static_cast<double>(vScale));

    const auto normalizedOffset = face.modOffset(vm::vec2f{offsetX, offsetY});
    return face.setParallelUvAxes(
      uAxis,
      vAxis,
      UvAttributes{
        .offset = normalizedOffset,
        .scale = vm::vec2f{uScale, vScale},
        .rotation = 0.0f,
      });
  }
  case UvWrapMode::Planar: {
    const auto projN = ctx.meanNormal;
    if (vm::abs(vm::dot(projN, N)) >= 0.15)
    {
      const auto ref =
        std::abs(projN.z()) < 0.99 ? vm::vec3d{0.0, 0.0, 1.0} : vm::vec3d{0.0, 1.0, 0.0};
      const auto projU = vm::normalize(vm::cross(ref, projN));
      const auto projV = vm::normalize(vm::cross(projN, projU));
      return applyAnchoredProjection(face, projU, projV, ctx.center, baseScale);
    }

    const auto uAxis = vm::normalize(vm::cross(projN, N));
    const auto vAxis = vm::normalize(vm::cross(uAxis, N));
    return applyAnchoredProjection(face, uAxis, vAxis, ctx.center, baseScale);
  }
  case UvWrapMode::Box: {
    const auto uAxis = std::abs(N.z()) > 0.70710678
                         ? vm::normalize(vm::vec3d{1.0, 0.0, 0.0} - N.x() * N)
                         : vm::normalize(vm::cross(vm::vec3d{0.0, 0.0, 1.0}, N));
    const auto vAxis = vm::normalize(vm::cross(uAxis, N));
    return applyAnchoredProjection(face, uAxis, vAxis, ctx.bounds.min, baseScale);
  }
    switchDefault();
  }
}

} // namespace tb::mdl

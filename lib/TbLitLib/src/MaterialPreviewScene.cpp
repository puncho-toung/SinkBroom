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

#include "lit/MaterialPreviewScene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string_view>
#include <utility>

namespace tb::lit
{
namespace
{

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.0f * kPi;
constexpr float kDeg2Rad = kPi / 180.0f;
constexpr float kRad2Deg = 180.0f / kPi;

float dot3(const vm::vec3f& a, const vm::vec3f& b)
{
  return a.x() * b.x() + a.y() * b.y() + a.z() * b.z();
}

vm::vec3f cross3(const vm::vec3f& a, const vm::vec3f& b)
{
  return vm::vec3f{
    a.y() * b.z() - a.z() * b.y(),
    a.z() * b.x() - a.x() * b.z(),
    a.x() * b.y() - a.y() * b.x()};
}

float lengthSq3(const vm::vec3f& v)
{
  return dot3(v, v);
}

vm::vec3f normalizeSafe(const vm::vec3f& v, const vm::vec3f& fallback)
{
  const float lenSq = lengthSq3(v);
  if (lenSq <= 1e-12f || !std::isfinite(lenSq))
  {
    return fallback;
  }
  const float invLen = 1.0f / std::sqrt(lenSq);
  return vm::vec3f{v.x() * invLen, v.y() * invLen, v.z() * invLen};
}

vm::vec4f computeTangent(
  const vm::vec3f& normal, const vm::vec3f& dPdu, const vm::vec3f& dPdv)
{
  const vm::vec3f n = normalizeSafe(normal, vm::vec3f{0.0f, 0.0f, 1.0f});
  vm::vec3f t = dPdu - n * dot3(n, dPdu);
  float lenSq = lengthSq3(t);
  if (lenSq <= 1e-12f || !std::isfinite(lenSq))
  {
    const vm::vec3f ref =
      (std::abs(n.z()) < 0.9f) ? vm::vec3f{0.0f, 0.0f, 1.0f} : vm::vec3f{1.0f, 0.0f, 0.0f};
    t = cross3(ref, n);
    lenSq = lengthSq3(t);
  }
  const float invLen = 1.0f / std::sqrt(lenSq);
  t = vm::vec3f{t.x() * invLen, t.y() * invLen, t.z() * invLen};

  // Doom 3 idDrawVert convention: bitangent = cross(N, T) * tangent.w
  const float w = (dot3(cross3(n, t), dPdv) >= 0.0f) ? 1.0f : -1.0f;
  return vm::vec4f{t.x(), t.y(), t.z(), w};
}

// Emits a non-degenerate triangle with Doom 3 CW winding:
// dot(cross(v1.pos - v0.pos, v2.pos - v0.pos), avgNormal) < 0.
void emitCwTriangle(
  LitCustomSurface& surf, std::uint32_t i0, std::uint32_t i1, std::uint32_t i2)
{
  const auto& v0 = surf.vertices[i0];
  const auto& v1 = surf.vertices[i1];
  const auto& v2 = surf.vertices[i2];
  const vm::vec3f e1 = v1.pos - v0.pos;
  const vm::vec3f e2 = v2.pos - v0.pos;
  const vm::vec3f c = cross3(e1, e2);
  if (lengthSq3(c) <= 1e-10f)
  {
    return;
  }
  const vm::vec3f avgN = v0.normal + v1.normal + v2.normal;
  if (dot3(c, avgN) > 0.0f)
  {
    std::swap(i1, i2);
  }
  surf.indices.push_back(i0);
  surf.indices.push_back(i1);
  surf.indices.push_back(i2);
}

LitCustomSurface buildSphereSurface(const std::string& materialName, const float uvScale)
{
  constexpr float kRadius = 64.0f;
  constexpr std::uint32_t kLonSegs = 64u;
  constexpr std::uint32_t kLatSegs = 48u;

  LitCustomSurface surf;
  surf.materialName = materialName;
  surf.hasNormal = true;
  surf.hasTangent = true;
  surf.hasColor = false;
  surf.texelUv = false;

  const std::uint32_t stride = kLonSegs + 1u;
  surf.vertices.reserve(static_cast<std::size_t>(kLatSegs + 1u) * stride);
  surf.indices.reserve(static_cast<std::size_t>(kLatSegs) * kLonSegs * 6u);

  for (std::uint32_t lat = 0; lat <= kLatSegs; ++lat)
  {
    const float vFrac = static_cast<float>(lat) / static_cast<float>(kLatSegs);
    const float theta = vFrac * kPi;
    const float sinTheta = std::sin(theta);
    const float cosTheta = std::cos(theta);

    for (std::uint32_t lon = 0; lon <= kLonSegs; ++lon)
    {
      const float uFrac = static_cast<float>(lon) / static_cast<float>(kLonSegs);
      const float phi = uFrac * kTwoPi;
      const float sinPhi = std::sin(phi);
      const float cosPhi = std::cos(phi);

      // Front center at phi = 0 faces -Y (towards default orbit camera at -Y);
      // increasing phi moves left-to-right (+X) on screen.
      const vm::vec3f n{sinTheta * sinPhi, -sinTheta * cosPhi, cosTheta};
      const vm::vec3f pos = n * kRadius;
      const vm::vec3f dPdu{cosPhi, sinPhi, 0.0f};
      const vm::vec3f dPdv{cosTheta * sinPhi, -cosTheta * cosPhi, -sinTheta};

      LitCustomVertex vert;
      vert.pos = pos;
      vert.uv = vm::vec2f{uFrac * 2.0f * uvScale, vFrac * uvScale};
      vert.normal = normalizeSafe(n, vm::vec3f{0.0f, 0.0f, 1.0f});
      vert.tangent = computeTangent(vert.normal, dPdu, dPdv);
      surf.vertices.push_back(vert);
    }
  }

  for (std::uint32_t lat = 0; lat < kLatSegs; ++lat)
  {
    for (std::uint32_t lon = 0; lon < kLonSegs; ++lon)
    {
      const std::uint32_t i00 = lat * stride + lon;
      const std::uint32_t i10 = i00 + 1u;
      const std::uint32_t i01 = (lat + 1u) * stride + lon;
      const std::uint32_t i11 = i01 + 1u;

      if (lat > 0u)
      {
        emitCwTriangle(surf, i00, i10, i11);
      }
      if (lat + 1u < kLatSegs)
      {
        emitCwTriangle(surf, i00, i11, i01);
      }
    }
  }

  return surf;
}

LitCustomSurface buildRoundedCubeSurface(
  const std::string& materialName, const float uvScale)
{
  constexpr float kHalfExtent = 52.0f;
  constexpr float kBevelRadius = 8.0f;
  constexpr float kInner = kHalfExtent - kBevelRadius;

  // Non-uniform 17-sample 1D grid across [-52, +52] concentrating 4 arc steps on each
  // bevel zone [-52, -44] and [+44, +52] and 8 steps across the flat interior [-44, +44].
  constexpr std::uint32_t kBevelSteps = 4u;
  constexpr std::uint32_t kFlatSteps = 8u;
  constexpr std::uint32_t kGridSegs = kBevelSteps * 2u + kFlatSteps; // 16
  constexpr std::uint32_t kGridCount = kGridSegs + 1u;               // 17

  std::array<float, kGridCount> coords{};
  for (std::uint32_t i = 0; i < kBevelSteps; ++i)
  {
    const float f = static_cast<float>(i) / static_cast<float>(kBevelSteps);
    coords[i] = -kHalfExtent + f * kBevelRadius;
  }
  for (std::uint32_t i = 0; i <= kFlatSteps; ++i)
  {
    const float f = static_cast<float>(i) / static_cast<float>(kFlatSteps);
    coords[kBevelSteps + i] = -kInner + f * (2.0f * kInner);
  }
  for (std::uint32_t i = 1; i <= kBevelSteps; ++i)
  {
    const float f = static_cast<float>(i) / static_cast<float>(kBevelSteps);
    coords[kBevelSteps + kFlatSteps + i] = kInner + f * kBevelRadius;
  }

  struct CubeFaceBasis
  {
    vm::vec3f out;
    vm::vec3f right;
    vm::vec3f down;
  };

  // Every face satisfies cross(right, down) == -out so (i00, i10, i11) is Doom 3 CW.
  constexpr std::array<CubeFaceBasis, 6> kFaces = {{
    {{0.0f, -1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}},  // Front (-Y)
    {{0.0f, 1.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}},  // Back (+Y)
    {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, -1.0f}},   // Right (+X)
    {{-1.0f, 0.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, -1.0f}}, // Left (-X)
    {{0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, -1.0f, 0.0f}},   // Top (+Z)
    {{0.0f, 0.0f, -1.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}},   // Bottom (-Z)
  }};

  LitCustomSurface surf;
  surf.materialName = materialName;
  surf.hasNormal = true;
  surf.hasTangent = true;
  surf.hasColor = false;
  surf.texelUv = false;

  surf.vertices.reserve(6u * kGridCount * kGridCount);
  surf.indices.reserve(6u * kGridSegs * kGridSegs * 6u);

  const float invSpan = 1.0f / (2.0f * kHalfExtent);

  for (const auto& face : kFaces)
  {
    const auto base = static_cast<std::uint32_t>(surf.vertices.size());

    for (std::uint32_t iy = 0; iy < kGridCount; ++iy)
    {
      const float qy = coords[iy];
      const float v = (qy + kHalfExtent) * invSpan * uvScale;

      for (std::uint32_t ix = 0; ix < kGridCount; ++ix)
      {
        const float qx = coords[ix];
        const float u = (qx + kHalfExtent) * invSpan * uvScale;

        const vm::vec3f cubePos = face.out * kHalfExtent + face.right * qx + face.down * qy;
        const vm::vec3f clamped{
          std::clamp(cubePos.x(), -kInner, kInner),
          std::clamp(cubePos.y(), -kInner, kInner),
          std::clamp(cubePos.z(), -kInner, kInner)};
        const vm::vec3f n = normalizeSafe(cubePos - clamped, face.out);
        const vm::vec3f pos = clamped + n * kBevelRadius;

        LitCustomVertex vert;
        vert.pos = pos;
        vert.uv = vm::vec2f{u, v};
        vert.normal = n;
        vert.tangent = computeTangent(n, face.right, face.down);
        surf.vertices.push_back(vert);
      }
    }

    for (std::uint32_t iy = 0; iy < kGridSegs; ++iy)
    {
      for (std::uint32_t ix = 0; ix < kGridSegs; ++ix)
      {
        const std::uint32_t i00 = base + iy * kGridCount + ix;
        const std::uint32_t i10 = i00 + 1u;
        const std::uint32_t i01 = base + (iy + 1u) * kGridCount + ix;
        const std::uint32_t i11 = i01 + 1u;

        emitCwTriangle(surf, i00, i10, i11);
        emitCwTriangle(surf, i00, i11, i01);
      }
    }
  }

  return surf;
}

LitCustomSurface buildCylinderSurface(
  const std::string& materialName, const float uvScale)
{
  constexpr float kRadius = 52.0f;
  constexpr float kHalfHeight = 56.0f;
  constexpr float kBevel = 4.0f;
  constexpr float kInnerR = kRadius - kBevel;
  constexpr float kInnerH = kHalfHeight - kBevel;
  constexpr std::uint32_t kRadialSegs = 64u;
  constexpr std::uint32_t kBevelSegs = 4u;
  constexpr std::uint32_t kSideSegs = 4u;

  struct ProfileRing
  {
    float r;
    float z;
    float nr;
    float nz;
    float vCoord;
  };

  std::vector<ProfileRing> rings;
  rings.reserve(kBevelSegs * 2u + kSideSegs + 1u);

  // Top bevel: angle 0 (top rim, nr=0, nz=+1) -> pi/2 (side top, nr=1, nz=0)
  for (std::uint32_t i = 0; i <= kBevelSegs; ++i)
  {
    const float a = (static_cast<float>(i) / static_cast<float>(kBevelSegs)) * (0.5f * kPi);
    const float sa = std::sin(a);
    const float ca = std::cos(a);
    rings.push_back(ProfileRing{kInnerR + kBevel * sa, kInnerH + kBevel * ca, sa, ca, 0.0f});
  }
  // Barrel side rings (excluding top which is already last ring of top bevel)
  for (std::uint32_t i = 1; i < kSideSegs; ++i)
  {
    const float f = static_cast<float>(i) / static_cast<float>(kSideSegs);
    const float z = kInnerH - f * (2.0f * kInnerH);
    rings.push_back(ProfileRing{kRadius, z, 1.0f, 0.0f, 0.0f});
  }
  // Bottom bevel: angle pi/2 (side bottom, nr=1, nz=0) -> pi (bottom rim, nr=0, nz=-1)
  for (std::uint32_t i = 0; i <= kBevelSegs; ++i)
  {
    const float a =
      0.5f * kPi + (static_cast<float>(i) / static_cast<float>(kBevelSegs)) * (0.5f * kPi);
    const float sa = std::sin(a);
    const float ca = std::cos(a);
    rings.push_back(ProfileRing{kInnerR + kBevel * sa, -kInnerH + kBevel * ca, sa, ca, 0.0f});
  }

  // Arc-length normalize V across the entire profile [0, 1]
  float totalArc = 0.0f;
  for (std::size_t i = 1; i < rings.size(); ++i)
  {
    const float dr = rings[i].r - rings[i - 1].r;
    const float dz = rings[i].z - rings[i - 1].z;
    totalArc += std::sqrt(dr * dr + dz * dz);
    rings[i].vCoord = totalArc;
  }
  const float invTotalArc = (totalArc > 1e-6f) ? (1.0f / totalArc) : 1.0f;
  for (auto& ring : rings)
  {
    ring.vCoord *= invTotalArc;
  }

  LitCustomSurface surf;
  surf.materialName = materialName;
  surf.hasNormal = true;
  surf.hasTangent = true;
  surf.hasColor = false;
  surf.texelUv = false;

  const std::uint32_t stride = kRadialSegs + 1u;
  const auto numRings = static_cast<std::uint32_t>(rings.size());
  surf.vertices.reserve(
    static_cast<std::size_t>(numRings) * stride + 2u * (static_cast<std::size_t>(stride) + 1u));
  surf.indices.reserve(
    static_cast<std::size_t>(numRings - 1u) * kRadialSegs * 6u
    + 2u * static_cast<std::size_t>(kRadialSegs) * 3u);

  // Side + bevel revolution mesh
  for (std::uint32_t rIdx = 0; rIdx < numRings; ++rIdx)
  {
    const auto& ring = rings[rIdx];
    const float v = ring.vCoord * uvScale;

    for (std::uint32_t lon = 0; lon <= kRadialSegs; ++lon)
    {
      const float uFrac = static_cast<float>(lon) / static_cast<float>(kRadialSegs);
      const float phi = uFrac * kTwoPi;
      const float sinPhi = std::sin(phi);
      const float cosPhi = std::cos(phi);

      const vm::vec3f radial{sinPhi, -cosPhi, 0.0f};
      const vm::vec3f dPdu{cosPhi, sinPhi, 0.0f};
      const vm::vec3f n = normalizeSafe(
        vm::vec3f{ring.nr * radial.x(), ring.nr * radial.y(), ring.nz},
        vm::vec3f{0.0f, -1.0f, 0.0f});
      // Downward tangent along the profile matches increasing v
      const vm::vec3f dPdv{ring.nz * radial.x(), ring.nz * radial.y(), -ring.nr};

      LitCustomVertex vert;
      vert.pos = vm::vec3f{ring.r * radial.x(), ring.r * radial.y(), ring.z};
      vert.uv = vm::vec2f{uFrac * 2.0f * uvScale, v};
      vert.normal = n;
      vert.tangent = computeTangent(n, dPdu, dPdv);
      surf.vertices.push_back(vert);
    }
  }

  for (std::uint32_t rIdx = 0; rIdx + 1u < numRings; ++rIdx)
  {
    for (std::uint32_t lon = 0; lon < kRadialSegs; ++lon)
    {
      const std::uint32_t i00 = rIdx * stride + lon;
      const std::uint32_t i10 = i00 + 1u;
      const std::uint32_t i01 = (rIdx + 1u) * stride + lon;
      const std::uint32_t i11 = i01 + 1u;

      emitCwTriangle(surf, i00, i10, i11);
      emitCwTriangle(surf, i00, i11, i01);
    }
  }

  // Top cap (+Z) with planar circular UVs
  {
    const vm::vec3f n{0.0f, 0.0f, 1.0f};
    const vm::vec3f dPdu{1.0f, 0.0f, 0.0f};
    const vm::vec3f dPdv{0.0f, -1.0f, 0.0f};
    const vm::vec4f tangent = computeTangent(n, dPdu, dPdv);

    const auto centerIdx = static_cast<std::uint32_t>(surf.vertices.size());
    LitCustomVertex centerVert;
    centerVert.pos = vm::vec3f{0.0f, 0.0f, kHalfHeight};
    centerVert.uv = vm::vec2f{0.5f * uvScale, 0.5f * uvScale};
    centerVert.normal = n;
    centerVert.tangent = tangent;
    surf.vertices.push_back(centerVert);

    const auto rimBase = static_cast<std::uint32_t>(surf.vertices.size());
    for (std::uint32_t lon = 0; lon <= kRadialSegs; ++lon)
    {
      const float phi = (static_cast<float>(lon) / static_cast<float>(kRadialSegs)) * kTwoPi;
      const float sinPhi = std::sin(phi);
      const float cosPhi = std::cos(phi);
      const float x = kInnerR * sinPhi;
      const float y = -kInnerR * cosPhi;

      LitCustomVertex rim;
      rim.pos = vm::vec3f{x, y, kHalfHeight};
      rim.uv = vm::vec2f{(0.5f + 0.5f * sinPhi) * uvScale, (0.5f + 0.5f * cosPhi) * uvScale};
      rim.normal = n;
      rim.tangent = tangent;
      surf.vertices.push_back(rim);
    }

    for (std::uint32_t lon = 0; lon < kRadialSegs; ++lon)
    {
      emitCwTriangle(surf, centerIdx, rimBase + lon + 1u, rimBase + lon);
    }
  }

  // Bottom cap (-Z) with planar circular UVs
  {
    const vm::vec3f n{0.0f, 0.0f, -1.0f};
    const vm::vec3f dPdu{1.0f, 0.0f, 0.0f};
    const vm::vec3f dPdv{0.0f, 1.0f, 0.0f};
    const vm::vec4f tangent = computeTangent(n, dPdu, dPdv);

    const auto centerIdx = static_cast<std::uint32_t>(surf.vertices.size());
    LitCustomVertex centerVert;
    centerVert.pos = vm::vec3f{0.0f, 0.0f, -kHalfHeight};
    centerVert.uv = vm::vec2f{0.5f * uvScale, 0.5f * uvScale};
    centerVert.normal = n;
    centerVert.tangent = tangent;
    surf.vertices.push_back(centerVert);

    const auto rimBase = static_cast<std::uint32_t>(surf.vertices.size());
    for (std::uint32_t lon = 0; lon <= kRadialSegs; ++lon)
    {
      const float phi = (static_cast<float>(lon) / static_cast<float>(kRadialSegs)) * kTwoPi;
      const float sinPhi = std::sin(phi);
      const float cosPhi = std::cos(phi);
      const float x = kInnerR * sinPhi;
      const float y = -kInnerR * cosPhi;

      LitCustomVertex rim;
      rim.pos = vm::vec3f{x, y, -kHalfHeight};
      rim.uv = vm::vec2f{(0.5f + 0.5f * sinPhi) * uvScale, (0.5f - 0.5f * cosPhi) * uvScale};
      rim.normal = n;
      rim.tangent = tangent;
      surf.vertices.push_back(rim);
    }

    for (std::uint32_t lon = 0; lon < kRadialSegs; ++lon)
    {
      emitCwTriangle(surf, centerIdx, rimBase + lon, rimBase + lon + 1u);
    }
  }

  return surf;
}

LitCustomSurface buildFlatQuadSurface(const std::string& materialName, const float uvScale)
{
  constexpr float kHalfSize = 64.0f;
  constexpr std::uint32_t kGridSegs = 32u;
  constexpr std::uint32_t kGridCount = kGridSegs + 1u;

  const vm::vec3f n{0.0f, -1.0f, 0.0f};
  const vm::vec3f dPdu{1.0f, 0.0f, 0.0f};
  const vm::vec3f dPdv{0.0f, 0.0f, -1.0f};
  const vm::vec4f tangent = computeTangent(n, dPdu, dPdv);

  LitCustomSurface surf;
  surf.materialName = materialName;
  surf.hasNormal = true;
  surf.hasTangent = true;
  surf.hasColor = false;
  surf.texelUv = false;

  surf.vertices.reserve(static_cast<std::size_t>(kGridCount) * kGridCount);
  surf.indices.reserve(static_cast<std::size_t>(kGridSegs) * kGridSegs * 6u);

  for (std::uint32_t iy = 0; iy < kGridCount; ++iy)
  {
    const float vFrac = static_cast<float>(iy) / static_cast<float>(kGridSegs);
    const float z = kHalfSize - vFrac * (2.0f * kHalfSize);

    for (std::uint32_t ix = 0; ix < kGridCount; ++ix)
    {
      const float uFrac = static_cast<float>(ix) / static_cast<float>(kGridSegs);
      const float x = -kHalfSize + uFrac * (2.0f * kHalfSize);

      LitCustomVertex vert;
      vert.pos = vm::vec3f{x, 0.0f, z};
      vert.uv = vm::vec2f{
        ((x + kHalfSize) / (2.0f * kHalfSize)) * uvScale,
        (1.0f - (z + kHalfSize) / (2.0f * kHalfSize)) * uvScale};
      vert.normal = n;
      vert.tangent = tangent;
      surf.vertices.push_back(vert);
    }
  }

  for (std::uint32_t iy = 0; iy < kGridSegs; ++iy)
  {
    for (std::uint32_t ix = 0; ix < kGridSegs; ++ix)
    {
      const std::uint32_t i00 = iy * kGridCount + ix;
      const std::uint32_t i10 = i00 + 1u;
      const std::uint32_t i01 = (iy + 1u) * kGridCount + ix;
      const std::uint32_t i11 = i01 + 1u;

      emitCwTriangle(surf, i00, i10, i11);
      emitCwTriangle(surf, i00, i11, i01);
    }
  }

  return surf;
}

SnapshotString pushString(Snapshot& snap, const std::string_view text)
{
  const auto off = static_cast<std::uint32_t>(snap.strings.size());
  snap.strings.append(text.data(), text.size());
  return SnapshotString{off, static_cast<std::uint32_t>(text.size())};
}

void pushKeyValue(Snapshot& snap, const std::string_view k, const std::string_view v)
{
  SnapshotKeyValue kv{};
  kv.key = pushString(snap, k);
  kv.value = pushString(snap, v);
  snap.keyValues.push_back(kv);
}

std::string formatVec3(const vm::vec3f& v)
{
  char buf[96];
  std::snprintf(buf, sizeof(buf), "%.4f %.4f %.4f", v.x(), v.y(), v.z());
  return std::string{buf};
}

} // namespace

std::vector<StudioLightSpec> buildStudioLightSpecs(const StudioLightRigParams& params)
{
  struct BaseLight
  {
    vm::vec3f pos;
    float radius;
    vm::vec3f color;
  };

  std::array<BaseLight, 3> base{};
  switch (params.preset)
  {
  case StudioLightPreset::ThreePoint:
    base = {{
      {{140.0f, -160.0f, 140.0f}, 560.0f, {1.15f, 1.10f, 1.02f}},
      {{-160.0f, -120.0f, 40.0f}, 520.0f, {0.48f, 0.58f, 0.76f}},
      {{40.0f, 180.0f, 130.0f}, 540.0f, {0.78f, 0.84f, 0.96f}},
    }};
    break;
  case StudioLightPreset::Sunlight:
    base = {{
      {{110.0f, -150.0f, 210.0f}, 680.0f, {1.55f, 1.44f, 1.24f}},
      {{-140.0f, -110.0f, 80.0f}, 560.0f, {0.36f, 0.46f, 0.65f}},
      {{60.0f, 170.0f, 90.0f}, 500.0f, {0.35f, 0.40f, 0.50f}},
    }};
    break;
  case StudioLightPreset::Softbox:
    base = {{
      {{130.0f, -170.0f, 110.0f}, 620.0f, {0.95f, 0.95f, 0.96f}},
      {{-150.0f, -150.0f, 100.0f}, 620.0f, {0.85f, 0.88f, 0.94f}},
      {{0.0f, 160.0f, 180.0f}, 620.0f, {0.75f, 0.78f, 0.84f}},
    }};
    break;
  case StudioLightPreset::DarkEmissive:
    base = {{
      {{140.0f, -160.0f, 140.0f}, 520.0f, {0.10f, 0.11f, 0.14f}},
      {{-160.0f, -120.0f, 40.0f}, 480.0f, {0.05f, 0.06f, 0.09f}},
      {{40.0f, 180.0f, 130.0f}, 520.0f, {0.14f, 0.16f, 0.22f}},
    }};
    break;
  }

  const float intensity =
    std::isfinite(params.intensity) ? std::clamp(params.intensity, 0.0f, 4.0f) : 1.0f;
  const float azDeltaRad =
    (std::isfinite(params.azimuthDeg) ? params.azimuthDeg : 0.0f) * kDeg2Rad;
  const float elDeltaDeg =
    std::isfinite(params.elevationDeg) ? params.elevationDeg : 0.0f;

  std::vector<StudioLightSpec> specs;
  specs.reserve(base.size());

  for (const auto& b : base)
  {
    const float dist = std::sqrt(lengthSq3(b.pos));
    const float baseAz = std::atan2(b.pos.y(), b.pos.x());
    const float baseElDeg =
      std::asin(std::clamp(b.pos.z() / std::max(dist, 1e-4f), -1.0f, 1.0f)) * kRad2Deg;

    const float az = baseAz + azDeltaRad;
    const float el = std::clamp(baseElDeg + elDeltaDeg, -75.0f, 85.0f) * kDeg2Rad;

    const float cosEl = std::cos(el);
    const vm::vec3f pos{
      dist * cosEl * std::cos(az),
      dist * cosEl * std::sin(az),
      dist * std::sin(el)};

    StudioLightSpec spec;
    spec.position = pos;
    spec.direction = normalizeSafe(-pos, vm::vec3f{0.0f, 0.0f, -1.0f});
    spec.radius = b.radius;
    spec.color = b.color * intensity;
    specs.push_back(spec);
  }

  return specs;
}

std::vector<LitCustomSurface> buildMaterialPreviewMesh(
  const MaterialPreviewGeometryKind kind,
  const std::string& materialName,
  const float uvScale)
{
  const float safeUvScale = (std::isfinite(uvScale) && uvScale > 1e-4f) ? uvScale : 1.0f;
  std::vector<LitCustomSurface> out;
  out.reserve(1u);
  switch (kind)
  {
  case MaterialPreviewGeometryKind::Sphere:
    out.push_back(buildSphereSurface(materialName, safeUvScale));
    break;
  case MaterialPreviewGeometryKind::RoundedCube:
    out.push_back(buildRoundedCubeSurface(materialName, safeUvScale));
    break;
  case MaterialPreviewGeometryKind::Cylinder:
    out.push_back(buildCylinderSurface(materialName, safeUvScale));
    break;
  case MaterialPreviewGeometryKind::FlatQuad:
    out.push_back(buildFlatQuadSurface(materialName, safeUvScale));
    break;
  }
  return out;
}

std::shared_ptr<const Snapshot> buildMaterialStudioSnapshot(
  const std::uint64_t generation,
  const std::uint64_t sequence,
  const bool initial,
  const StudioLightRigParams& lightParams)
{
  auto snap = std::make_shared<Snapshot>();
  snap->generation = generation;
  snap->sequence = sequence;

  if (initial)
  {
    SnapshotEntity ws{};
    ws.id = 1;
    ws.classname = pushString(*snap, "worldspawn");
    ws.keys.first = static_cast<std::uint32_t>(snap->keyValues.size());
    pushKeyValue(*snap, "classname", "worldspawn");
    ws.keys.count = 1;
    snap->entities.push_back(ws);
  }

  const auto lights = buildStudioLightSpecs(lightParams);
  for (std::size_t i = 0; i < lights.size(); ++i)
  {
    const PreviewId lightId = 10u + static_cast<PreviewId>(i);
    const auto& spec = lights[i];

    SnapshotEntity le{};
    le.id = lightId;
    le.classname = pushString(*snap, "light");
    le.keys.first = static_cast<std::uint32_t>(snap->keyValues.size());
    pushKeyValue(*snap, "classname", "light");
    pushKeyValue(*snap, "origin", formatVec3(spec.position));
    pushKeyValue(
      *snap, "light_radius", formatVec3(vm::vec3f{spec.radius, spec.radius, spec.radius}));
    pushKeyValue(*snap, "_color", formatVec3(spec.color));
    pushKeyValue(*snap, "noshadows", (i == 0u) ? "0" : "1");
    le.keys.count = 5;
    snap->entities.push_back(le);

    SnapshotNode ln{};
    ln.id = lightId;
    ln.entity = lightId;
    ln.kind = SnapshotNodeKind::Light;
    ln.visible = true;
    snap->nodes.push_back(ln);
  }

  return snap;
}

LitCamera buildOrbitCamera(
  const float yawDeg,
  const float pitchDeg,
  const float distance,
  const float fovDeg,
  const std::uint32_t viewportWidthPx,
  const std::uint32_t viewportHeightPx)
{
  const float safeDist = std::isfinite(distance) ? std::max(1.0f, distance) : 200.0f;
  const float safeYaw = (std::isfinite(yawDeg) ? yawDeg : 0.0f) * kDeg2Rad;
  const float safePitch =
    std::clamp(std::isfinite(pitchDeg) ? pitchDeg : 0.0f, -89.0f, 89.0f) * kDeg2Rad;

  const float cosP = std::cos(safePitch);
  const vm::vec3f eye{
    safeDist * cosP * std::sin(safeYaw),
    -safeDist * cosP * std::cos(safeYaw),
    safeDist * std::sin(safePitch)};

  const vm::vec3f dir = normalizeSafe(-eye, vm::vec3f{0.0f, 1.0f, 0.0f});
  const vm::vec3f right = normalizeSafe(cross3(dir, vm::vec3f{0.0f, 0.0f, 1.0f}), vm::vec3f{1.0f, 0.0f, 0.0f});
  const vm::vec3f up = normalizeSafe(cross3(right, dir), vm::vec3f{0.0f, 0.0f, 1.0f});

  LitCamera cam{};
  cam.position = eye;
  cam.direction = dir;
  cam.right = right;
  cam.up = up;
  cam.zoomedFovDeg = std::isfinite(fovDeg) ? std::clamp(fovDeg, 10.0f, 150.0f) : 55.0f;
  cam.nearPlane = 1.0f;
  cam.farPlane = 4096.0f;
  cam.viewportWidthPx = std::max<std::uint32_t>(16u, viewportWidthPx);
  cam.viewportHeightPx = std::max<std::uint32_t>(16u, viewportHeightPx);
  return cam;
}

} // namespace tb::lit

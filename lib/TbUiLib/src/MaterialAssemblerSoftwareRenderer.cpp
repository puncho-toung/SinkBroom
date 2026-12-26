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

#include "MaterialAssemblerSoftwareRenderer.h"

#include <QThread>
#include <QThreadPool>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <latch>
#include <limits>
#include <utility>

namespace tb::ui
{
namespace
{

constexpr float Pi = 3.14159265358979323846f;
constexpr float Inv255 = 1.0f / 255.0f;

struct Vec3
{
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;

  Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
  Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
  Vec3 operator-() const { return {-x, -y, -z}; }
  Vec3 operator*(const float s) const { return {x * s, y * s, z * s}; }
  Vec3 operator*(const Vec3& o) const { return {x * o.x, y * o.y, z * o.z}; }
};

inline float dot3(const Vec3& a, const Vec3& b)
{
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 cross3(const Vec3& a, const Vec3& b)
{
  return {
    a.y * b.z - a.z * b.y,
    a.z * b.x - a.x * b.z,
    a.x * b.y - a.y * b.x,
  };
}

inline float length3(const Vec3& v)
{
  return std::sqrt(dot3(v, v));
}

inline Vec3 normalize3(const Vec3& v)
{
  const float len = length3(v);
  if (len <= 1e-6f)
  {
    return {0.0f, 0.0f, 1.0f};
  }
  return v * (1.0f / len);
}

inline Vec3 lerp3(const Vec3& a, const Vec3& b, const float t)
{
  return a + (b - a) * t;
}

inline Vec3 reflect3(const Vec3& incident, const Vec3& n)
{
  return incident - n * (2.0f * dot3(incident, n));
}

inline Vec3 rotateLightVector(
  const Vec3& basePos, const float azimuthDeg, const float elevationDeg)
{
  const float dist = std::max(length3(basePos), 1e-4f);
  const float baseAz = std::atan2(basePos.y, basePos.x);
  const float baseElDeg =
    std::asin(std::clamp(basePos.z / dist, -1.0f, 1.0f)) * (180.0f / Pi);

  const float az = baseAz + azimuthDeg * (Pi / 180.0f);
  const float el = std::clamp(baseElDeg + elevationDeg, -75.0f, 85.0f) * (Pi / 180.0f);
  const float cosEl = std::cos(el);
  return {
    dist * cosEl * std::cos(az),
    dist * cosEl * std::sin(az),
    dist * std::sin(el),
  };
}

// Exact IEC 61966-2-1 sRGB EOTF 256-entry LUT
inline const std::array<float, 256>& srgbByteToLinearLut()
{
  static const auto lut = []() {
    auto t = std::array<float, 256>{};
    for (size_t i = 0; i < 256; ++i)
    {
      const float c = static_cast<float>(i) / 255.0f;
      t[i] = (c <= 0.04045f) ? (c / 12.92f)
                             : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }
    return t;
  }();
  return lut;
}

// Exact IEC 61966-2-1 linear-to-sRGB OETF 4096-entry LUT
inline const std::array<std::uint8_t, 4096>& linearToSrgbByteLut()
{
  static const auto lut = []() {
    auto t = std::array<std::uint8_t, 4096>{};
    for (size_t i = 0; i < 4096; ++i)
    {
      const float lin = static_cast<float>(i) / 4095.0f;
      const float srgb = (lin <= 0.0031308f)
                           ? (12.92f * lin)
                           : (1.055f * std::pow(lin, 1.0f / 2.4f) - 0.055f);
      t[i] = static_cast<std::uint8_t>(
        std::lround(std::clamp(srgb, 0.0f, 1.0f) * 255.0f));
    }
    return t;
  }();
  return lut;
}

inline std::uint8_t linearToSrgbByteExact(const float lin)
{
  const float clamped = std::clamp(lin, 0.0f, 1.0f);
  const size_t idx =
    std::min<size_t>(4095u, static_cast<size_t>(clamped * 4095.0f + 0.5f));
  return linearToSrgbByteLut()[idx];
}

// ACES Narkowicz filmic tone curve
inline float acesFilmic(const float x)
{
  constexpr float a = 2.51f;
  constexpr float b = 0.03f;
  constexpr float c = 2.43f;
  constexpr float d = 0.59f;
  constexpr float e = 0.14f;
  const float num = x * (a * x + b);
  const float den = x * (c * x + d) + e;
  return std::clamp(num / den, 0.0f, 1.0f);
}

inline std::uint8_t toneMapAcesToSrgbByte(const float hdr)
{
  if (hdr <= 0.0f || !std::isfinite(hdr))
  {
    return 0u;
  }
  const float mapped = acesFilmic(hdr);
  const size_t idx =
    std::min<size_t>(4095u, static_cast<size_t>(mapped * 4095.0f + 0.5f));
  return linearToSrgbByteLut()[idx];
}

inline Vec3 srgbFloatToLinear(const Vec3& c)
{
  const auto conv = [](const float v) {
    const float clamped = std::clamp(v, 0.0f, 1.0f);
    return (clamped <= 0.04045f)
             ? (clamped / 12.92f)
             : std::pow((clamped + 0.055f) / 1.055f, 2.4f);
  };
  return {conv(c.x), conv(c.y), conv(c.z)};
}

struct SurfaceHit
{
  bool hit = false;
  float t = 0.0f;
  Vec3 pos{};
  Vec3 geomN{};
  Vec3 tangent{};
  Vec3 bitangent{};
  Vec3 gradU{};
  Vec3 gradV{};
  float u = 0.0f;
  float v = 0.0f;
};

inline float roundedBoxSdf(const Vec3& p)
{
  constexpr float inner = 44.0f; // halfExtent (52) - bevel (8)
  constexpr float bevel = 8.0f;
  const float qx = std::abs(p.x) - inner;
  const float qy = std::abs(p.y) - inner;
  const float qz = std::abs(p.z) - inner;
  const float mx = std::max(qx, 0.0f);
  const float my = std::max(qy, 0.0f);
  const float mz = std::max(qz, 0.0f);
  const float outside = std::sqrt(mx * mx + my * my + mz * mz);
  const float inside = std::min(std::max(qx, std::max(qy, qz)), 0.0f);
  return outside + inside - bevel;
}

inline Vec3 roundedBoxNormal(const Vec3& p)
{
  constexpr float inner = 44.0f;
  const float qx = std::abs(p.x) - inner;
  const float qy = std::abs(p.y) - inner;
  const float qz = std::abs(p.z) - inner;
  const float mx = std::max(qx, 0.0f);
  const float my = std::max(qy, 0.0f);
  const float mz = std::max(qz, 0.0f);
  const float sx = (p.x >= 0.0f) ? 1.0f : -1.0f;
  const float sy = (p.y >= 0.0f) ? 1.0f : -1.0f;
  const float sz = (p.z >= 0.0f) ? 1.0f : -1.0f;
  const float len = std::sqrt(mx * mx + my * my + mz * mz);
  if (len > 1e-6f)
  {
    const float invLen = 1.0f / len;
    return {sx * mx * invLen, sy * my * invLen, sz * mz * invLen};
  }
  if (qx >= qy && qx >= qz)
  {
    return {sx, 0.0f, 0.0f};
  }
  if (qy >= qz)
  {
    return {0.0f, sy, 0.0f};
  }
  return {0.0f, 0.0f, sz};
}

inline bool intersectAabb(
  const Vec3& ro, const Vec3& rd, const float halfExtent, float& outTMin, float& outTMax)
{
  float tMin = -std::numeric_limits<float>::infinity();
  float tMax = std::numeric_limits<float>::infinity();

  const auto slab = [&](const float o, const float d) -> bool {
    if (std::abs(d) < 1e-8f)
    {
      return std::abs(o) <= halfExtent;
    }
    const float invD = 1.0f / d;
    float t0 = (-halfExtent - o) * invD;
    float t1 = (halfExtent - o) * invD;
    if (t0 > t1)
    {
      std::swap(t0, t1);
    }
    tMin = std::max(tMin, t0);
    tMax = std::min(tMax, t1);
    return tMin <= tMax;
  };

  if (!slab(ro.x, rd.x) || !slab(ro.y, rd.y) || !slab(ro.z, rd.z))
  {
    return false;
  }
  if (tMax < 0.0f)
  {
    return false;
  }
  outTMin = std::max(0.0f, tMin);
  outTMax = tMax;
  return true;
}

inline SurfaceHit intersectShape(
  const MaterialPreviewShape shape,
  const Vec3& eye,
  const Vec3& rayDir,
  const float uvScale,
  const bool twoSided,
  const float sphereC)
{
  SurfaceHit h{};

  if (shape == MaterialPreviewShape::Sphere)
  {
    constexpr float radius = 64.0f;
    constexpr float invRadius = 1.0f / radius;
    constexpr float invTwoPi = 1.0f / (2.0f * Pi);
    constexpr float invPi = 1.0f / Pi;

    const float b = dot3(eye, rayDir);
    const float disc = b * b - sphereC;
    if (disc >= 0.0f)
    {
      const float t = -b - std::sqrt(disc);
      if (t > 0.0f)
      {
        h.hit = true;
        h.t = t;
        h.pos = eye + rayDir * t;
        h.geomN = h.pos * invRadius;
        const float phi = std::atan2(h.geomN.y, h.geomN.x);
        const float theta = std::acos(std::clamp(h.geomN.z, -1.0f, 1.0f));
        h.u = (phi * invTwoPi + 0.5f) * 2.0f * uvScale;
        h.v = (theta * invPi) * uvScale;
        const float rxy = std::hypot(h.geomN.x, h.geomN.y);
        h.tangent = (rxy > 1e-5f) ? Vec3{-h.geomN.y / rxy, h.geomN.x / rxy, 0.0f}
                                  : Vec3{1.0f, 0.0f, 0.0f};
        h.bitangent = normalize3(cross3(h.tangent, h.geomN));
        h.gradU = h.tangent * (uvScale / (Pi * radius * std::max(rxy, 0.05f)));
        h.gradV = h.bitangent * (uvScale / (Pi * radius));
      }
    }
    return h;
  }

  if (shape == MaterialPreviewShape::RoundedCube)
  {
    constexpr float halfExtent = 52.0f;
    constexpr float invTwoExtent = 1.0f / (2.0f * halfExtent);

    float tMin = 0.0f;
    float tMax = 0.0f;
    if (!intersectAabb(eye, rayDir, halfExtent + 0.25f, tMin, tMax))
    {
      return h;
    }

    float t = tMin;
    bool hitBox = false;
    for (int step = 0; step < 32; ++step)
    {
      const Vec3 p = eye + rayDir * t;
      const float d = roundedBoxSdf(p);
      if (d < 0.015f)
      {
        hitBox = true;
        break;
      }
      t += d;
      if (t > tMax + 0.25f)
      {
        break;
      }
    }

    if (hitBox)
    {
      h.hit = true;
      h.t = t;
      h.pos = eye + rayDir * t;
      h.geomN = roundedBoxNormal(h.pos);

      const float ax = std::abs(h.geomN.x);
      const float ay = std::abs(h.geomN.y);
      const float az = std::abs(h.geomN.z);

      Vec3 refT{};
      if (ay >= ax && ay >= az)
      {
        if (h.geomN.y < 0.0f)
        {
          // Front (-Y): right = +X, down = -Z
          h.u = ((h.pos.x + halfExtent) * invTwoExtent) * uvScale;
          h.v = (1.0f - (h.pos.z + halfExtent) * invTwoExtent) * uvScale;
          refT = {1.0f, 0.0f, 0.0f};
        }
        else
        {
          // Back (+Y): right = -X, down = -Z
          h.u = (1.0f - (h.pos.x + halfExtent) * invTwoExtent) * uvScale;
          h.v = (1.0f - (h.pos.z + halfExtent) * invTwoExtent) * uvScale;
          refT = {-1.0f, 0.0f, 0.0f};
        }
      }
      else if (ax >= ay && ax >= az)
      {
        if (h.geomN.x >= 0.0f)
        {
          // Right (+X): right = +Y, down = -Z
          h.u = ((h.pos.y + halfExtent) * invTwoExtent) * uvScale;
          h.v = (1.0f - (h.pos.z + halfExtent) * invTwoExtent) * uvScale;
          refT = {0.0f, 1.0f, 0.0f};
        }
        else
        {
          // Left (-X): right = -Y, down = -Z
          h.u = (1.0f - (h.pos.y + halfExtent) * invTwoExtent) * uvScale;
          h.v = (1.0f - (h.pos.z + halfExtent) * invTwoExtent) * uvScale;
          refT = {0.0f, -1.0f, 0.0f};
        }
      }
      else
      {
        if (h.geomN.z >= 0.0f)
        {
          // Top (+Z): right = +X, down = -Y
          h.u = ((h.pos.x + halfExtent) * invTwoExtent) * uvScale;
          h.v = (1.0f - (h.pos.y + halfExtent) * invTwoExtent) * uvScale;
          refT = {1.0f, 0.0f, 0.0f};
        }
        else
        {
          // Bottom (-Z): right = +X, down = +Y
          h.u = ((h.pos.x + halfExtent) * invTwoExtent) * uvScale;
          h.v = ((h.pos.y + halfExtent) * invTwoExtent) * uvScale;
          refT = {1.0f, 0.0f, 0.0f};
        }
      }

      // Orthonormal TBN matching Doom 3 +G = +dP/dv (cross(tangent, geomN) == +dP/dv)
      h.tangent = normalize3(refT - h.geomN * dot3(refT, h.geomN));
      h.bitangent = normalize3(cross3(h.tangent, h.geomN));
      h.gradU = h.tangent * (uvScale * invTwoExtent);
      h.gradV = h.bitangent * (uvScale * invTwoExtent);
    }
    return h;
  }

  if (shape == MaterialPreviewShape::Cylinder)
  {
    constexpr float radius = 52.0f;
    constexpr float halfH = 56.0f;
    constexpr float invTwoPi = 1.0f / (2.0f * Pi);
    constexpr float invHeight = 1.0f / (2.0f * halfH);
    constexpr float invTwoR = 1.0f / (2.0f * radius);

    float bestT = std::numeric_limits<float>::infinity();
    int hitPart = 0; // 1 = side, 2 = top cap, 3 = bottom cap

    // Side cylinder x^2 + y^2 = radius^2, |z| <= halfH
    const float a = rayDir.x * rayDir.x + rayDir.y * rayDir.y;
    if (a > 1e-8f)
    {
      const float b = eye.x * rayDir.x + eye.y * rayDir.y;
      const float c = eye.x * eye.x + eye.y * eye.y - radius * radius;
      const float disc = b * b - a * c;
      if (disc >= 0.0f)
      {
        const float tSide = (-b - std::sqrt(disc)) / a;
        if (tSide > 0.0f && tSide < bestT)
        {
          const float zHit = eye.z + rayDir.z * tSide;
          if (std::abs(zHit) <= halfH)
          {
            bestT = tSide;
            hitPart = 1;
          }
        }
      }
    }

    // Top and bottom disk caps z = +/- halfH
    if (std::abs(rayDir.z) > 1e-6f)
    {
      const float tTop = (halfH - eye.z) / rayDir.z;
      if (tTop > 0.0f && tTop < bestT)
      {
        const float px = eye.x + rayDir.x * tTop;
        const float py = eye.y + rayDir.y * tTop;
        if (px * px + py * py <= radius * radius)
        {
          bestT = tTop;
          hitPart = 2;
        }
      }

      const float tBot = (-halfH - eye.z) / rayDir.z;
      if (tBot > 0.0f && tBot < bestT)
      {
        const float px = eye.x + rayDir.x * tBot;
        const float py = eye.y + rayDir.y * tBot;
        if (px * px + py * py <= radius * radius)
        {
          bestT = tBot;
          hitPart = 3;
        }
      }
    }

    if (hitPart != 0)
    {
      h.hit = true;
      h.t = bestT;
      h.pos = eye + rayDir * bestT;

      if (hitPart == 1)
      {
        h.geomN = normalize3({h.pos.x, h.pos.y, 0.0f});
        const float phi = std::atan2(h.geomN.y, h.geomN.x);
        h.u = (phi * invTwoPi + 0.5f) * 2.0f * uvScale;
        h.v = (0.5f - h.pos.z * invHeight) * uvScale;
        h.tangent = {-h.geomN.y, h.geomN.x, 0.0f};
        h.bitangent = {0.0f, 0.0f, -1.0f}; // == cross(tangent, geomN) == +dP/dv
        h.gradU = h.tangent * (uvScale / (Pi * radius));
        h.gradV = h.bitangent * (uvScale * invHeight);
      }
      else if (hitPart == 2)
      {
        h.geomN = {0.0f, 0.0f, 1.0f};
        h.tangent = {1.0f, 0.0f, 0.0f};
        h.bitangent = {0.0f, -1.0f, 0.0f}; // == cross(tangent, geomN) == +dP/dv
        h.u = (h.pos.x * invTwoR + 0.5f) * uvScale;
        h.v = (0.5f - h.pos.y * invTwoR) * uvScale;
        h.gradU = h.tangent * (uvScale * invTwoR);
        h.gradV = h.bitangent * (uvScale * invTwoR);
      }
      else
      {
        h.geomN = {0.0f, 0.0f, -1.0f};
        h.tangent = {1.0f, 0.0f, 0.0f};
        h.bitangent = {0.0f, 1.0f, 0.0f}; // == cross(tangent, geomN) == +dP/dv
        h.u = (h.pos.x * invTwoR + 0.5f) * uvScale;
        h.v = (h.pos.y * invTwoR + 0.5f) * uvScale;
        h.gradU = h.tangent * (uvScale * invTwoR);
        h.gradV = h.bitangent * (uvScale * invTwoR);
      }
    }
    return h;
  }

  // MaterialPreviewShape::FlatQuad: x, z in [-64, 64], y = 0, facing -Y
  {
    constexpr float radius = 64.0f;
    constexpr float invTwoRadius = 1.0f / (2.0f * radius);
    if (std::abs(rayDir.y) > 1e-5f)
    {
      const float t = -eye.y / rayDir.y;
      if (t > 0.0f)
      {
        const Vec3 p = eye + rayDir * t;
        if (std::abs(p.x) <= radius && std::abs(p.z) <= radius)
        {
          if (rayDir.y > 0.0f)
          {
            h.hit = true;
            h.t = t;
            h.pos = p;
            h.geomN = {0.0f, -1.0f, 0.0f};
            h.tangent = {1.0f, 0.0f, 0.0f};
            h.bitangent = {0.0f, 0.0f, -1.0f};
            h.u = ((p.x + radius) * invTwoRadius) * uvScale;
            h.v = (1.0f - (p.z + radius) * invTwoRadius) * uvScale;
            h.gradU = {uvScale * invTwoRadius, 0.0f, 0.0f};
            h.gradV = {0.0f, 0.0f, -uvScale * invTwoRadius};
          }
          else if (twoSided)
          {
            // Back face: flip geomN AND tangent so cross(tangent, geomN) == bitangent
            // (+dP/dv) is never inverted.
            h.hit = true;
            h.t = t;
            h.pos = p;
            h.geomN = {0.0f, 1.0f, 0.0f};
            h.tangent = {-1.0f, 0.0f, 0.0f};
            h.bitangent = {0.0f, 0.0f, -1.0f};
            h.u = (1.0f - (p.x + radius) * invTwoRadius) * uvScale;
            h.v = (1.0f - (p.z + radius) * invTwoRadius) * uvScale;
            h.gradU = {-uvScale * invTwoRadius, 0.0f, 0.0f};
            h.gradV = {0.0f, 0.0f, -uvScale * invTwoRadius};
          }
        }
      }
    }
    return h;
  }
}

inline float computeMipLod(
  const int texW,
  const int texH,
  const float dudx,
  const float dvdx,
  const float dudy,
  const float dvdy,
  const float lodScale)
{
  const float fw = static_cast<float>(texW);
  const float fh = static_cast<float>(texH);
  const float rhoX = std::hypot(dudx * fw, dvdx * fh);
  const float rhoY = std::hypot(dudy * fw, dvdy * fh);
  const float rho = std::max(rhoX, rhoY) * lodScale;
  if (rho <= 1.0f)
  {
    return 0.0f;
  }
  return std::log2(rho);
}

struct StudioLight
{
  Vec3 dir;
  Vec3 color;
};

struct StudioRig
{
  std::array<StudioLight, 3> lights{};
  int lightCount = 0;
  float iblScale = 1.0f;
  Vec3 softboxDir0{};
  Vec3 softboxDir1{};
};

StudioRig buildStudioRig(
  const MaterialPreviewLightingPreset preset,
  const float azimuthDeg,
  const float elevationDeg,
  const float rawIntensity)
{
  StudioRig rig{};
  const float intensity = std::clamp(rawIntensity, 0.0f, 4.0f);

  const auto makeDir = [&](const Vec3& basePos) {
    return normalize3(rotateLightVector(basePos, azimuthDeg, elevationDeg));
  };

  rig.softboxDir0 = makeDir({120.0f, -140.0f, 180.0f});
  rig.softboxDir1 = makeDir({-170.0f, -60.0f, 95.0f});

  switch (preset)
  {
  case MaterialPreviewLightingPreset::ThreePoint:
    rig.lights[0] = {makeDir({140.0f, -160.0f, 140.0f}), Vec3{2.40f, 2.30f, 2.15f} * intensity};
    rig.lights[1] = {makeDir({-160.0f, -120.0f, 40.0f}), Vec3{0.65f, 0.80f, 1.05f} * intensity};
    rig.lights[2] = {makeDir({40.0f, 180.0f, 130.0f}), Vec3{1.15f, 1.22f, 1.40f} * intensity};
    rig.lightCount = 3;
    rig.iblScale = 1.0f * intensity;
    break;

  case MaterialPreviewLightingPreset::Sunlight:
    rig.lights[0] = {makeDir({110.0f, -150.0f, 210.0f}), Vec3{3.35f, 3.12f, 2.74f} * intensity};
    rig.lights[1] = {makeDir({-140.0f, -110.0f, 80.0f}), Vec3{0.55f, 0.72f, 1.00f} * intensity};
    rig.lights[2] = {makeDir({60.0f, 170.0f, 90.0f}), Vec3{0.48f, 0.54f, 0.68f} * intensity};
    rig.lightCount = 3;
    rig.iblScale = 1.15f * intensity;
    break;

  case MaterialPreviewLightingPreset::Softbox:
    rig.lights[0] = {makeDir({130.0f, -170.0f, 110.0f}), Vec3{1.85f, 1.85f, 1.88f} * intensity};
    rig.lights[1] = {makeDir({-150.0f, -150.0f, 100.0f}), Vec3{1.65f, 1.70f, 1.82f} * intensity};
    rig.lights[2] = {makeDir({0.0f, 160.0f, 180.0f}), Vec3{1.35f, 1.40f, 1.52f} * intensity};
    rig.lightCount = 3;
    rig.iblScale = 1.35f * intensity;
    break;

  case MaterialPreviewLightingPreset::DarkEmissive:
    rig.lights[0] = {makeDir({140.0f, -160.0f, 140.0f}), Vec3{0.16f, 0.18f, 0.22f} * intensity};
    rig.lights[1] = {makeDir({-160.0f, -120.0f, 40.0f}), Vec3{0.08f, 0.10f, 0.14f} * intensity};
    rig.lights[2] = {makeDir({40.0f, 180.0f, 130.0f}), Vec3{0.22f, 0.25f, 0.34f} * intensity};
    rig.lightCount = 3;
    rig.iblScale = 0.10f * intensity;
    break;
  }

  return rig;
}

inline Vec3 ggxLightContribution(
  const Vec3& N,
  const Vec3& V,
  const Vec3& L,
  const Vec3& lightColor,
  const Vec3& albedoLinear,
  const float roughness,
  const float metallic,
  const Vec3& f0,
  const bool isLegacySpec)
{
  const float ndotl = std::max(dot3(N, L), 0.0f);
  if (ndotl <= 0.0f)
  {
    return {0.0f, 0.0f, 0.0f};
  }
  const float ndotv = std::max(dot3(N, V), 1e-4f);
  const Vec3 H = normalize3(L + V);
  const float ndoth = std::max(dot3(N, H), 0.0f);
  const float vdoth = std::max(dot3(V, H), 0.0f);

  const float a = std::max(roughness * roughness, 0.02f);
  const float a2 = a * a;
  const float denom = ndoth * ndoth * (a2 - 1.0f) + 1.0f;
  const float D = a2 / (Pi * denom * denom + 1e-6f);

  const float k = (roughness + 1.0f) * (roughness + 1.0f) * 0.125f;
  const float gV = ndotv / (ndotv * (1.0f - k) + k);
  const float gL = ndotl / (ndotl * (1.0f - k) + k);
  const float G = gV * gL;

  const float oneMinusVdotH = 1.0f - vdoth;
  const float om2 = oneMinusVdotH * oneMinusVdotH;
  const float fresnelPow = om2 * om2 * oneMinusVdotH;
  const Vec3 F = {
    f0.x + (1.0f - f0.x) * fresnelPow,
    f0.y + (1.0f - f0.y) * fresnelPow,
    f0.z + (1.0f - f0.z) * fresnelPow,
  };

  const Vec3 spec = F * ((D * G) / std::max(4.0f * ndotv * ndotl, 1e-4f));
  const Vec3 kD = isLegacySpec
                    ? Vec3{1.0f - F.x, 1.0f - F.y, 1.0f - F.z}
                    : Vec3{
                        (1.0f - F.x) * (1.0f - metallic),
                        (1.0f - F.y) * (1.0f - metallic),
                        (1.0f - F.z) * (1.0f - metallic),
                      };
  const Vec3 diffuse = (albedoLinear * kD) * (1.0f / Pi);
  return (diffuse + spec) * lightColor * ndotl;
}

// Analytical studio hemisphere + softbox environment IBL (prefiltered by roughness)
inline Vec3 evaluateStudioIbl(
  const Vec3& N,
  const Vec3& V,
  const Vec3& albedoLinear,
  const float roughness,
  const float metallic,
  const Vec3& f0,
  const bool isLegacySpec,
  const StudioRig& rig)
{
  const float ndotv = std::max(dot3(N, V), 1e-4f);
  const float oneMinusR = std::max(1.0f - roughness, 0.0f);
  const Vec3 maxF = {
    std::max(oneMinusR, f0.x),
    std::max(oneMinusR, f0.y),
    std::max(oneMinusR, f0.z),
  };
  const float omv = 1.0f - ndotv;
  const float omv2 = omv * omv;
  const float fresnelPow = omv2 * omv2 * omv;
  const Vec3 F = {
    f0.x + (maxF.x - f0.x) * fresnelPow,
    f0.y + (maxF.y - f0.y) * fresnelPow,
    f0.z + (maxF.z - f0.z) * fresnelPow,
  };

  // Diffuse hemisphere irradiance
  const float skyT = std::clamp(N.z * 0.5f + 0.5f, 0.0f, 1.0f);
  const Vec3 groundIrr = {0.050f, 0.054f, 0.064f};
  const Vec3 skyIrr = {0.220f, 0.245f, 0.295f};
  const Vec3 irradiance = lerp3(groundIrr, skyIrr, skyT);

  const Vec3 kD = isLegacySpec
                    ? Vec3{1.0f - F.x, 1.0f - F.y, 1.0f - F.z}
                    : Vec3{
                        (1.0f - F.x) * (1.0f - metallic),
                        (1.0f - F.y) * (1.0f - metallic),
                        (1.0f - F.z) * (1.0f - metallic),
                      };
  const Vec3 diffuseIbl = albedoLinear * kD * irradiance;

  // Roughness-prefiltered specular studio environment along reflection direction R
  const Vec3 R = normalize3(reflect3(-V, N));
  const float rSky = std::clamp(R.z * 0.5f + 0.5f, 0.0f, 1.0f);
  const Vec3 studioFloor = {0.045f, 0.050f, 0.062f};
  const Vec3 studioCeiling = {0.220f, 0.250f, 0.305f};
  Vec3 envSpec = lerp3(studioFloor, studioCeiling, rSky);

  // Subtle horizon studio cyclorama band (softens with roughness)
  const float horizonSpread = 3.5f * (1.0f - 0.65f * roughness);
  const float horizonBand = std::exp(-(R.z * horizonSpread) * (R.z * horizonSpread));
  envSpec = envSpec + Vec3{0.14f, 0.155f, 0.185f} * (horizonBand * (1.0f - 0.4f * roughness));

  // Two studio softbox reflection cards whose sharpness narrows for smooth metals
  const float lobeExp = 2.0f + (1.0f - roughness) * (1.0f - roughness) * 26.0f;
  const float lobeGain = 1.0f / (1.0f + roughness * roughness * 2.5f);
  const float card0 = std::pow(std::max(dot3(R, rig.softboxDir0), 0.0f), lobeExp);
  const float card1 = std::pow(std::max(dot3(R, rig.softboxDir1), 0.0f), lobeExp * 0.75f);
  envSpec = envSpec + Vec3{1.15f, 1.12f, 1.06f} * (card0 * lobeGain)
            + Vec3{0.55f, 0.65f, 0.85f} * (card1 * lobeGain);

  const float envBrdfScale = 1.0f - roughness * 0.42f;
  const Vec3 specularIbl = envSpec * F * envBrdfScale;

  return (diffuseIbl + specularIbl) * rig.iblScale;
}

inline Vec3 evaluateStudioBackground(const float ndcX, const float ndcY)
{
  // Linear HDR vignette mapped through ACES + IEC sRGB OETF to #16181c (edges) .. #20242c (center)
  constexpr Vec3 edgeBg = {0.0155f, 0.0170f, 0.0215f};
  constexpr Vec3 centerBg = {0.0250f, 0.0290f, 0.0375f};
  const float r2 = ndcX * ndcX + ndcY * ndcY;
  const float t = std::clamp(1.0f - 0.58f * r2, 0.0f, 1.0f);
  const float smooth = t * t * (3.0f - 2.0f * t);
  return lerp3(edgeBg, centerBg, smooth);
}

} // namespace

void SoftwareMipChain::clear()
{
  m_levels.clear();
}

void SoftwareMipChain::build(const img::Image& src, const SoftwareMipMode mode)
{
  m_levels.clear();
  m_mode = mode;

  if (
    src.width == 0 || src.height == 0
    || src.pixels.size() < src.width * src.height * 4u)
  {
    return;
  }

  const auto& srgbLut = srgbByteToLinearLut();
  (void)linearToSrgbByteLut();

  MipLevel base{};
  base.width = static_cast<int>(src.width);
  base.height = static_cast<int>(src.height);
  base.rgba.assign(
    src.pixels.begin(),
    src.pixels.begin() + static_cast<std::ptrdiff_t>(src.width * src.height * 4u));
  m_levels.push_back(std::move(base));

  while (m_levels.back().width > 1 || m_levels.back().height > 1)
  {
    const auto& prev = m_levels.back();
    const int pw = prev.width;
    const int ph = prev.height;
    const int nw = std::max(1, pw / 2);
    const int nh = std::max(1, ph / 2);

    MipLevel next{};
    next.width = nw;
    next.height = nh;
    next.rgba.resize(static_cast<size_t>(nw) * static_cast<size_t>(nh) * 4u);

    for (int y = 0; y < nh; ++y)
    {
      const int y0 = std::min(y * 2, ph - 1);
      const int y1 = std::min(y * 2 + 1, ph - 1);
      for (int x = 0; x < nw; ++x)
      {
        const int x0 = std::min(x * 2, pw - 1);
        const int x1 = std::min(x * 2 + 1, pw - 1);

        const size_t o00 = (static_cast<size_t>(y0) * static_cast<size_t>(pw) + static_cast<size_t>(x0)) * 4u;
        const size_t o10 = (static_cast<size_t>(y0) * static_cast<size_t>(pw) + static_cast<size_t>(x1)) * 4u;
        const size_t o01 = (static_cast<size_t>(y1) * static_cast<size_t>(pw) + static_cast<size_t>(x0)) * 4u;
        const size_t o11 = (static_cast<size_t>(y1) * static_cast<size_t>(pw) + static_cast<size_t>(x1)) * 4u;
        const size_t dst = (static_cast<size_t>(y) * static_cast<size_t>(nw) + static_cast<size_t>(x)) * 4u;

        const auto* p00 = prev.rgba.data() + o00;
        const auto* p10 = prev.rgba.data() + o10;
        const auto* p01 = prev.rgba.data() + o01;
        const auto* p11 = prev.rgba.data() + o11;

        const std::uint8_t avgAlpha = static_cast<std::uint8_t>(
          (static_cast<unsigned>(p00[3]) + static_cast<unsigned>(p10[3])
           + static_cast<unsigned>(p01[3]) + static_cast<unsigned>(p11[3]) + 2u)
          >> 2u);

        if (mode == SoftwareMipMode::Srgb)
        {
          const float r = 0.25f * (srgbLut[p00[0]] + srgbLut[p10[0]] + srgbLut[p01[0]] + srgbLut[p11[0]]);
          const float g = 0.25f * (srgbLut[p00[1]] + srgbLut[p10[1]] + srgbLut[p01[1]] + srgbLut[p11[1]]);
          const float b = 0.25f * (srgbLut[p00[2]] + srgbLut[p10[2]] + srgbLut[p01[2]] + srgbLut[p11[2]]);
          next.rgba[dst + 0] = linearToSrgbByteExact(r);
          next.rgba[dst + 1] = linearToSrgbByteExact(g);
          next.rgba[dst + 2] = linearToSrgbByteExact(b);
          next.rgba[dst + 3] = avgAlpha;
        }
        else if (mode == SoftwareMipMode::Normal)
        {
          const auto unpack = [](const std::uint8_t v) {
            return static_cast<float>(v) * (2.0f * Inv255) - 1.0f;
          };
          const Vec3 sum = {
            unpack(p00[0]) + unpack(p10[0]) + unpack(p01[0]) + unpack(p11[0]),
            unpack(p00[1]) + unpack(p10[1]) + unpack(p01[1]) + unpack(p11[1]),
            unpack(p00[2]) + unpack(p10[2]) + unpack(p01[2]) + unpack(p11[2]),
          };
          const Vec3 n = normalize3(sum);
          const auto pack = [](const float v) {
            return static_cast<std::uint8_t>(
              std::lround(std::clamp(v * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
          };
          next.rgba[dst + 0] = pack(n.x);
          next.rgba[dst + 1] = pack(n.y);
          next.rgba[dst + 2] = pack(n.z);
          next.rgba[dst + 3] = avgAlpha;
        }
        else
        {
          next.rgba[dst + 0] = static_cast<std::uint8_t>(
            (static_cast<unsigned>(p00[0]) + static_cast<unsigned>(p10[0])
             + static_cast<unsigned>(p01[0]) + static_cast<unsigned>(p11[0]) + 2u)
            >> 2u);
          next.rgba[dst + 1] = static_cast<std::uint8_t>(
            (static_cast<unsigned>(p00[1]) + static_cast<unsigned>(p10[1])
             + static_cast<unsigned>(p01[1]) + static_cast<unsigned>(p11[1]) + 2u)
            >> 2u);
          next.rgba[dst + 2] = static_cast<std::uint8_t>(
            (static_cast<unsigned>(p00[2]) + static_cast<unsigned>(p10[2])
             + static_cast<unsigned>(p01[2]) + static_cast<unsigned>(p11[2]) + 2u)
            >> 2u);
          next.rgba[dst + 3] = avgAlpha;
        }
      }
    }

    m_levels.push_back(std::move(next));
  }
}

void SoftwareMipChain::sampleBilinearLevel(
  const int levelIdx, const float u, const float v, float outRgba[4]) const
{
  const auto& lvl = m_levels[static_cast<size_t>(levelIdx)];
  const int w = lvl.width;
  const int h = lvl.height;
  const auto* data = lvl.rgba.data();

  const float fx = u * static_cast<float>(w) - 0.5f;
  const float fy = v * static_cast<float>(h) - 0.5f;
  const int x0Raw = static_cast<int>(std::floor(fx));
  const int y0Raw = static_cast<int>(std::floor(fy));
  const float tx = fx - static_cast<float>(x0Raw);
  const float ty = fy - static_cast<float>(y0Raw);

  const int ix0 = ((x0Raw % w) + w) % w;
  const int ix1 = (ix0 + 1) % w;
  const int iy0 = ((y0Raw % h) + h) % h;
  const int iy1 = (iy0 + 1) % h;

  const auto* p00 = data + (static_cast<size_t>(iy0) * static_cast<size_t>(w) + static_cast<size_t>(ix0)) * 4u;
  const auto* p10 = data + (static_cast<size_t>(iy0) * static_cast<size_t>(w) + static_cast<size_t>(ix1)) * 4u;
  const auto* p01 = data + (static_cast<size_t>(iy1) * static_cast<size_t>(w) + static_cast<size_t>(ix0)) * 4u;
  const auto* p11 = data + (static_cast<size_t>(iy1) * static_cast<size_t>(w) + static_cast<size_t>(ix1)) * 4u;

  const float w00 = (1.0f - tx) * (1.0f - ty);
  const float w10 = tx * (1.0f - ty);
  const float w01 = (1.0f - tx) * ty;
  const float w11 = tx * ty;

  if (m_mode == SoftwareMipMode::Srgb)
  {
    const auto& srgbLut = srgbByteToLinearLut();
    outRgba[0] = w00 * srgbLut[p00[0]] + w10 * srgbLut[p10[0]] + w01 * srgbLut[p01[0]] + w11 * srgbLut[p11[0]];
    outRgba[1] = w00 * srgbLut[p00[1]] + w10 * srgbLut[p10[1]] + w01 * srgbLut[p01[1]] + w11 * srgbLut[p11[1]];
    outRgba[2] = w00 * srgbLut[p00[2]] + w10 * srgbLut[p10[2]] + w01 * srgbLut[p01[2]] + w11 * srgbLut[p11[2]];
    outRgba[3] = (w00 * static_cast<float>(p00[3]) + w10 * static_cast<float>(p10[3])
                  + w01 * static_cast<float>(p01[3]) + w11 * static_cast<float>(p11[3]))
                 * Inv255;
  }
  else if (m_mode == SoftwareMipMode::Normal)
  {
    const float s = 2.0f * Inv255;
    outRgba[0] = (w00 * static_cast<float>(p00[0]) + w10 * static_cast<float>(p10[0])
                  + w01 * static_cast<float>(p01[0]) + w11 * static_cast<float>(p11[0]))
                   * s
                 - 1.0f;
    outRgba[1] = (w00 * static_cast<float>(p00[1]) + w10 * static_cast<float>(p10[1])
                  + w01 * static_cast<float>(p01[1]) + w11 * static_cast<float>(p11[1]))
                   * s
                 - 1.0f;
    outRgba[2] = (w00 * static_cast<float>(p00[2]) + w10 * static_cast<float>(p10[2])
                  + w01 * static_cast<float>(p01[2]) + w11 * static_cast<float>(p11[2]))
                   * s
                 - 1.0f;
    outRgba[3] = (w00 * static_cast<float>(p00[3]) + w10 * static_cast<float>(p10[3])
                  + w01 * static_cast<float>(p01[3]) + w11 * static_cast<float>(p11[3]))
                 * Inv255;
  }
  else
  {
    outRgba[0] = (w00 * static_cast<float>(p00[0]) + w10 * static_cast<float>(p10[0])
                  + w01 * static_cast<float>(p01[0]) + w11 * static_cast<float>(p11[0]))
                 * Inv255;
    outRgba[1] = (w00 * static_cast<float>(p00[1]) + w10 * static_cast<float>(p10[1])
                  + w01 * static_cast<float>(p01[1]) + w11 * static_cast<float>(p11[1]))
                 * Inv255;
    outRgba[2] = (w00 * static_cast<float>(p00[2]) + w10 * static_cast<float>(p10[2])
                  + w01 * static_cast<float>(p01[2]) + w11 * static_cast<float>(p11[2]))
                 * Inv255;
    outRgba[3] = (w00 * static_cast<float>(p00[3]) + w10 * static_cast<float>(p10[3])
                  + w01 * static_cast<float>(p01[3]) + w11 * static_cast<float>(p11[3]))
                 * Inv255;
  }
}

void SoftwareMipChain::sampleTrilinear(
  const float u, const float v, const float lod, float outRgba[4]) const
{
  if (m_levels.empty())
  {
    outRgba[0] = 0.0f;
    outRgba[1] = 0.0f;
    outRgba[2] = 0.0f;
    outRgba[3] = 1.0f;
    return;
  }

  const float wu = u - std::floor(u);
  const float wv = v - std::floor(v);

  const int maxLod = static_cast<int>(m_levels.size()) - 1;
  const float clampedLod = std::clamp(lod, 0.0f, static_cast<float>(maxLod));
  const int lod0 = static_cast<int>(std::floor(clampedLod));
  const int lod1 = std::min(lod0 + 1, maxLod);
  const float frac = clampedLod - static_cast<float>(lod0);

  if (lod0 == lod1 || frac < 1e-4f)
  {
    sampleBilinearLevel(lod0, wu, wv, outRgba);
    return;
  }

  float c0[4];
  float c1[4];
  sampleBilinearLevel(lod0, wu, wv, c0);
  sampleBilinearLevel(lod1, wu, wv, c1);
  const float invFrac = 1.0f - frac;
  outRgba[0] = c0[0] * invFrac + c1[0] * frac;
  outRgba[1] = c0[1] * invFrac + c1[1] * frac;
  outRgba[2] = c0[2] * invFrac + c1[2] * frac;
  outRgba[3] = c0[3] * invFrac + c1[3] * frac;
}

void MaterialAssemblerSoftwareRenderer::setBaseColor(const std::optional<img::Image>& img)
{
  if (img.has_value())
  {
    m_baseColor.build(*img, SoftwareMipMode::Srgb);
  }
  else
  {
    m_baseColor.clear();
  }
}

void MaterialAssemblerSoftwareRenderer::setNormal(const std::optional<img::Image>& img)
{
  if (img.has_value())
  {
    m_normal.build(*img, SoftwareMipMode::Normal);
  }
  else
  {
    m_normal.clear();
  }
}

void MaterialAssemblerSoftwareRenderer::setRmao(const std::optional<img::Image>& img)
{
  if (img.has_value())
  {
    m_rmao.build(*img, SoftwareMipMode::Linear);
  }
  else
  {
    m_rmao.clear();
  }
}

void MaterialAssemblerSoftwareRenderer::setEmissive(const std::optional<img::Image>& img)
{
  if (img.has_value())
  {
    m_emissive.build(*img, SoftwareMipMode::Srgb);
  }
  else
  {
    m_emissive.clear();
  }
}

void MaterialAssemblerSoftwareRenderer::setLegacySpecular(
  const std::optional<img::Image>& img)
{
  if (img.has_value())
  {
    m_legacySpecular.build(*img, SoftwareMipMode::Srgb);
  }
  else
  {
    m_legacySpecular.clear();
  }
}

QImage MaterialAssemblerSoftwareRenderer::render(
  const SoftwarePreviewRenderParams& params) const
{
  const int widthPx = std::max(1, params.widthPx);
  const int heightPx = std::max(1, params.heightPx);
  auto imgOut = QImage{widthPx, heightPx, QImage::Format_RGBA8888};

  // Ensure static LUTs are initialized once on the calling thread before parallel bands
  (void)srgbByteToLinearLut();
  (void)linearToSrgbByteLut();

  const float yawRad = params.yawDeg * (Pi / 180.0f);
  const float pitchRad = params.pitchDeg * (Pi / 180.0f);
  const float cp = std::cos(pitchRad);

  const Vec3 eye = {
    params.distance * cp * std::sin(yawRad),
    -params.distance * cp * std::cos(yawRad),
    params.distance * std::sin(pitchRad),
  };
  const Vec3 fwd = normalize3(-eye);
  const Vec3 right = normalize3(cross3(fwd, Vec3{0.0f, 0.0f, 1.0f}));
  const Vec3 up = normalize3(cross3(right, fwd));

  const float aspect = static_cast<float>(widthPx) / static_cast<float>(heightPx);
  const float tanHalfFovY = std::tan(22.5f * (Pi / 180.0f));
  const float tanHalfFovX = tanHalfFovY * aspect;
  const float invW = 1.0f / static_cast<float>(widthPx);
  const float invH = 1.0f / static_cast<float>(heightPx);

  const Vec3 dUnnormDx = right * (2.0f * invW * tanHalfFovX);
  const Vec3 dUnnormDy = up * (-2.0f * invH * tanHalfFovY);

  const StudioRig rig = buildStudioRig(
    params.lightingPreset,
    params.lightAzimuthDeg,
    params.lightElevationDeg,
    params.lightIntensity);

  const bool isLegacy = (params.workflow == mdl::MaterialWorkflowMode::LegacySpecular);
  const float uvScale = std::clamp(params.uvScale, 0.1f, 16.0f);
  const float sphereC = dot3(eye, eye) - 64.0f * 64.0f;
  const Vec3 fallbackAlbedoLin = srgbFloatToLinear({0.55f, 0.55f, 0.58f});

  const bool hasBase = m_baseColor.valid();
  const bool hasNormal = m_normal.valid();
  const bool hasRmao = !isLegacy && m_rmao.valid();
  const bool hasSpec = isLegacy && m_legacySpecular.valid();
  const bool hasEmissive = m_emissive.valid();

  static constexpr std::array<std::pair<float, float>, 4> RgssOffsets = {{
    {+0.125f, -0.375f},
    {+0.375f, +0.125f},
    {-0.125f, +0.375f},
    {-0.375f, -0.125f},
  }};
  static constexpr std::array<std::pair<float, float>, 1> SingleOffset = {{
    {0.0f, 0.0f},
  }};

  const auto* offsets = params.interactive ? SingleOffset.data() : RgssOffsets.data();
  const int sampleCount = params.interactive ? 1 : 4;
  const float invSampleCount = 1.0f / static_cast<float>(sampleCount);
  // Subtle -0.5 LOD bias on 4x RGSS keeps high-frequency textures crisp without shimmer
  const float lodScale = params.interactive ? 1.0f : 0.70710678f;

  auto* const baseBits = imgOut.bits();
  const qsizetype stride = imgOut.bytesPerLine();

  const auto shadeSample = [&](const float sx, const float sy) -> Vec3 {
    const float ndcX = 2.0f * sx * invW - 1.0f;
    const float ndcY = 1.0f - 2.0f * sy * invH;
    const Vec3 bgColor = evaluateStudioBackground(ndcX, ndcY);

    const Vec3 unnorm =
      fwd + right * (ndcX * tanHalfFovX) + up * (ndcY * tanHalfFovY);
    const float invLen = 1.0f / std::max(length3(unnorm), 1e-6f);
    const Vec3 rayDir = unnorm * invLen;

    const SurfaceHit hit = intersectShape(
      params.shape, eye, rayDir, uvScale, params.twoSided, sphereC);
    if (!hit.hit)
    {
      return bgColor;
    }

    // Project camera ray differentials onto the hit tangent plane (Igehy)
    const Vec3 dRayDx = (dUnnormDx - rayDir * dot3(dUnnormDx, rayDir)) * invLen;
    const Vec3 dRayDy = (dUnnormDy - rayDir * dot3(dUnnormDy, rayDir)) * invLen;
    const float dDotN = dot3(rayDir, hit.geomN);
    const float safeDenom =
      (std::abs(dDotN) > 0.05f) ? dDotN : ((dDotN < 0.0f) ? -0.05f : 0.05f);
    const float invDenom = 1.0f / safeDenom;
    const Vec3 dPdx = (dRayDx - rayDir * (dot3(dRayDx, hit.geomN) * invDenom)) * hit.t;
    const Vec3 dPdy = (dRayDy - rayDir * (dot3(dRayDy, hit.geomN) * invDenom)) * hit.t;

    const float dudx = dot3(dPdx, hit.gradU);
    const float dvdx = dot3(dPdx, hit.gradV);
    const float dudy = dot3(dPdy, hit.gradU);
    const float dvdy = dot3(dPdy, hit.gradV);

    Vec3 albedoLin = fallbackAlbedoLin;
    float baseAlpha = 1.0f;
    if (hasBase)
    {
      float b[4];
      const float lod = computeMipLod(
        m_baseColor.baseWidth(), m_baseColor.baseHeight(), dudx, dvdx, dudy, dvdy, lodScale);
      m_baseColor.sampleTrilinear(hit.u, hit.v, lod, b);
      albedoLin = {b[0], b[1], b[2]};
      baseAlpha = b[3];
    }

    if (params.alphaTest && baseAlpha < params.alphaTestThreshold)
    {
      return bgColor;
    }

    Vec3 N = hit.geomN;
    if (hasNormal)
    {
      float nb[4];
      const float lod = computeMipLod(
        m_normal.baseWidth(), m_normal.baseHeight(), dudx, dvdx, dudy, dvdy, lodScale);
      m_normal.sampleTrilinear(hit.u, hit.v, lod, nb);
      const float nz = std::max(nb[2], 0.05f);
      N = normalize3(hit.tangent * nb[0] + hit.bitangent * nb[1] + hit.geomN * nz);
    }

    float roughness = 0.72f;
    float metallic = 0.0f;
    float ao = 1.0f;
    Vec3 f0 = {0.04f, 0.04f, 0.04f};
    if (hasRmao)
    {
      float rb[4];
      const float lod = computeMipLod(
        m_rmao.baseWidth(), m_rmao.baseHeight(), dudx, dvdx, dudy, dvdy, lodScale);
      m_rmao.sampleTrilinear(hit.u, hit.v, lod, rb);
      roughness = std::clamp(rb[0], 0.04f, 1.0f);
      metallic = std::clamp(rb[1], 0.0f, 1.0f);
      ao = std::clamp(rb[2], 0.0f, 1.0f);
      f0 = {
        0.04f + (albedoLin.x - 0.04f) * metallic,
        0.04f + (albedoLin.y - 0.04f) * metallic,
        0.04f + (albedoLin.z - 0.04f) * metallic,
      };
    }
    else if (hasSpec)
    {
      float sb[4];
      const float lod = computeMipLod(
        m_legacySpecular.baseWidth(),
        m_legacySpecular.baseHeight(),
        dudx,
        dvdx,
        dudy,
        dvdy,
        lodScale);
      m_legacySpecular.sampleTrilinear(hit.u, hit.v, lod, sb);
      f0 = {sb[0], sb[1], sb[2]};
      const float specLum =
        std::sqrt(std::clamp(0.2126f * sb[0] + 0.7152f * sb[1] + 0.0722f * sb[2], 0.0f, 1.0f));
      roughness = std::clamp(1.0f - specLum * 0.75f, 0.12f, 0.92f);
    }

    const Vec3 V = normalize3(eye - hit.pos);

    // AO modulates ambient/IBL only; direct GGX lights are unoccluded by static AO.
    Vec3 lit = evaluateStudioIbl(N, V, albedoLin, roughness, metallic, f0, isLegacy, rig) * ao;
    for (int i = 0; i < rig.lightCount; ++i)
    {
      lit = lit
            + ggxLightContribution(
              N,
              V,
              rig.lights[static_cast<size_t>(i)].dir,
              rig.lights[static_cast<size_t>(i)].color,
              albedoLin,
              roughness,
              metallic,
              f0,
              isLegacy);
    }

    if (hasEmissive)
    {
      float eb[4];
      const float lod = computeMipLod(
        m_emissive.baseWidth(), m_emissive.baseHeight(), dudx, dvdx, dudy, dvdy, lodScale);
      m_emissive.sampleTrilinear(hit.u, hit.v, lod, eb);
      lit = lit + Vec3{eb[0], eb[1], eb[2]} * 1.8f;
    }

    if (params.translucent)
    {
      const float alpha = std::clamp(baseAlpha * 0.65f, 0.15f, 0.85f);
      return lit * alpha + bgColor * (1.0f - alpha);
    }
    return lit;
  };

  const auto renderRows = [&](const int yBegin, const int yEnd) {
    for (int py = yBegin; py < yEnd; ++py)
    {
      auto* row = baseBits + static_cast<qsizetype>(py) * stride;
      const float baseY = static_cast<float>(py) + 0.5f;
      for (int px = 0; px < widthPx; ++px)
      {
        const float baseX = static_cast<float>(px) + 0.5f;
        Vec3 accum{};
        for (int s = 0; s < sampleCount; ++s)
        {
          accum = accum + shadeSample(baseX + offsets[s].first, baseY + offsets[s].second);
        }
        const Vec3 hdr = accum * invSampleCount;
        row[px * 4 + 0] = toneMapAcesToSrgbByte(hdr.x);
        row[px * 4 + 1] = toneMapAcesToSrgbByte(hdr.y);
        row[px * 4 + 2] = toneMapAcesToSrgbByte(hdr.z);
        row[px * 4 + 3] = 255u;
      }
    }
  };

  auto* const pool = QThreadPool::globalInstance();
  const int poolCap = pool ? std::max(1, pool->maxThreadCount()) : 1;
  const bool onPoolThread = pool && pool->contains(QThread::currentThread());
  const int maxThreads = std::clamp(std::min(QThread::idealThreadCount(), poolCap), 1, 8);
  const int numBands =
    (pool && !onPoolThread && heightPx >= 96 && widthPx * heightPx >= 16384 && maxThreads > 1)
      ? std::min(maxThreads, heightPx / 24)
      : 1;

  if (numBands <= 1)
  {
    renderRows(0, heightPx);
  }
  else
  {
    std::latch done{numBands - 1};
    struct LatchJoinGuard
    {
      std::latch& latch;
      ~LatchJoinGuard() { latch.wait(); }
    } joinGuard{done};

    const int bandH = (heightPx + numBands - 1) / numBands;
    for (int b = 0; b < numBands - 1; ++b)
    {
      const int y0 = b * bandH;
      const int y1 = std::min(heightPx, y0 + bandH);
      bool started = false;
      try
      {
        started = pool->tryStart([&renderRows, &done, y0, y1]() noexcept {
          try
          {
            if (y0 < y1)
            {
              renderRows(y0, y1);
            }
          }
          catch (...)
          {
          }
          done.count_down();
        });
      }
      catch (...)
      {
        started = false;
      }
      if (!started)
      {
        try
        {
          if (y0 < y1)
          {
            renderRows(y0, y1);
          }
        }
        catch (...)
        {
        }
        done.count_down();
      }
    }
    try
    {
      const int lastY0 = (numBands - 1) * bandH;
      if (lastY0 < heightPx)
      {
        renderRows(lastY0, heightPx);
      }
    }
    catch (...)
    {
    }
  }

  return imgOut;
}

} // namespace tb::ui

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

#include "render/FrustumCuller.h"

#include "gl/Camera.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace tb::render
{

namespace
{

FrustumCuller::Plane normalizePlane(
  const double a, const double b, const double c, const double d)
{
  const double len = std::sqrt(a * a + b * b + c * c);
  if (!(len > 1e-12) || !std::isfinite(len))
  {
    return {};
  }
  const double inv = 1.0 / len;
  return FrustumCuller::Plane{
    vm::vec3f{
      static_cast<float>(a * inv),
      static_cast<float>(b * inv),
      static_cast<float>(c * inv)},
    static_cast<float>(d * inv),
    true};
}

} // namespace

FrustumCuller FrustumCuller::fromCamera(const gl::Camera& camera)
{
  // Build clip matrix in double precision to stay stable with large 262k far planes.
  // vm::mat4x4d is column-major: clip[col][row].
  const auto clip =
    vm::mat4x4d{camera.projectionMatrix()} * vm::mat4x4d{camera.viewMatrix()};

  const auto r0 = vm::vec4d{clip[0][0], clip[1][0], clip[2][0], clip[3][0]};
  const auto r1 = vm::vec4d{clip[0][1], clip[1][1], clip[2][1], clip[3][1]};
  const auto r2 = vm::vec4d{clip[0][2], clip[1][2], clip[2][2], clip[3][2]};
  const auto r3 = vm::vec4d{clip[0][3], clip[1][3], clip[2][3], clip[3][3]};

  auto culler = FrustumCuller{};
  culler.m_planes[0] =
    normalizePlane(r3.x() + r0.x(), r3.y() + r0.y(), r3.z() + r0.z(), r3.w() + r0.w());
  culler.m_planes[1] =
    normalizePlane(r3.x() - r0.x(), r3.y() - r0.y(), r3.z() - r0.z(), r3.w() - r0.w());
  culler.m_planes[2] =
    normalizePlane(r3.x() + r1.x(), r3.y() + r1.y(), r3.z() + r1.z(), r3.w() + r1.w());
  culler.m_planes[3] =
    normalizePlane(r3.x() - r1.x(), r3.y() - r1.y(), r3.z() - r1.z(), r3.w() - r1.w());
  culler.m_planes[4] =
    normalizePlane(r3.x() + r2.x(), r3.y() + r2.y(), r3.z() + r2.z(), r3.w() + r2.w());
  culler.m_planes[5] =
    normalizePlane(r3.x() - r2.x(), r3.y() - r2.y(), r3.z() - r2.z(), r3.w() - r2.w());
  return culler;
}

bool FrustumCuller::intersects(const vm::bbox3f& bounds) const
{
  if (!bounds.is_valid())
  {
    return false;
  }

  for (const auto& plane : m_planes)
  {
    if (!plane.valid)
    {
      continue;
    }

    const auto pVertex = vm::vec3f{
      plane.normal.x() >= 0.0f ? bounds.max.x() : bounds.min.x(),
      plane.normal.y() >= 0.0f ? bounds.max.y() : bounds.min.y(),
      plane.normal.z() >= 0.0f ? bounds.max.z() : bounds.min.z(),
    };

    if (vm::dot(plane.normal, pVertex) + plane.distance < 0.0f)
    {
      return false;
    }
  }
  return true;
}

vm::bbox3f FrustumCuller::transformBounds(
  const vm::bbox3f& bounds, const vm::mat4x4f& matrix)
{
  auto bMin = vm::vec3f::fill(std::numeric_limits<float>::max());
  auto bMax = vm::vec3f::fill(std::numeric_limits<float>::lowest());

  bounds.for_each_vertex([&](const vm::vec3f& corner) {
    const auto transformed = matrix * corner;
    bMin = vm::min(bMin, transformed);
    bMax = vm::max(bMax, transformed);
  });

  return vm::bbox3f{bMin, bMax};
}

float FrustumCuller::minPerpDistanceToBounds(
  const vm::bbox3f& bounds, const vm::vec3f& camPos, const vm::vec3f& camDir)
{
  const auto nearCorner = vm::vec3f{
    camDir.x() >= 0.0f ? bounds.min.x() : bounds.max.x(),
    camDir.y() >= 0.0f ? bounds.min.y() : bounds.max.y(),
    camDir.z() >= 0.0f ? bounds.min.z() : bounds.max.z(),
  };
  return std::max(vm::dot(nearCorner - camPos, camDir), 1.0f);
}

} // namespace tb::render

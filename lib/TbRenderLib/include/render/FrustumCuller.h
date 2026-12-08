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

#pragma once

#include "vm/bbox.h"
#include "vm/mat.h"
#include "vm/vec.h"

#include <array>

namespace tb::gl
{
class Camera;
}

namespace tb::render
{

/**
 * Six-plane view frustum extractor and AABB intersection tester derived directly from
 * a camera's projection * view matrix (supports both perspective and orthographic views).
 */
class FrustumCuller
{
public:
  struct Plane
  {
    vm::vec3f normal;
    float distance = 0.0f;
    bool valid = false;
  };

private:
  std::array<Plane, 6> m_planes;

public:
  static FrustumCuller fromCamera(const gl::Camera& camera);

  bool intersects(const vm::bbox3f& bounds) const;

  static vm::bbox3f transformBounds(
    const vm::bbox3f& bounds, const vm::mat4x4f& matrix);

  static float minPerpDistanceToBounds(
    const vm::bbox3f& bounds, const vm::vec3f& camPos, const vm::vec3f& camDir);
};

} // namespace tb::render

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

#include "base/Result.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <vector>

namespace tb::mdl
{
class BrushFace;

enum class UvWrapMode
{
  Cylindrical,
  Spherical,
  Planar,
  Box,
};

struct UvWrapContext
{
  vm::bbox3d bounds;
  vm::vec3d center;
  vm::vec3d axis;
  vm::vec3d tangent1;
  vm::vec3d tangent2;
  double minAxial = 0.0;
  double maxAxial = 0.0;
  double maxRadius = 1.0;
  double avgSphereRadius = 1.0;
  bool hasApex = false;
  double apexAxial = 0.0;
  vm::vec3d meanNormal;
  vm::vec2f referenceScale{1.0f, 1.0f};
  vm::vec2f referenceTextureSize{64.0f, 64.0f};
};

UvWrapContext computeUvWrapContext(const std::vector<const BrushFace*>& faces);

Result<void> applyUvWrap(
  BrushFace& face,
  const UvWrapContext& ctx,
  UvWrapMode mode,
  bool seamlessFit = true);

} // namespace tb::mdl

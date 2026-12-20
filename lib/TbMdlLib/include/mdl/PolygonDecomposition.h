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
#include "mdl/Brush.h"
#include "mdl/MapFormat.h"
#include "mdl/SurfaceAttributes.h"
#include "mdl/UvAttributes.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <string>
#include <vector>

namespace tb::mdl
{

struct PolygonPlaneFrame
{
  vm::vec3d origin;
  vm::vec3d normal;
  vm::vec3d uAxis;
  vm::vec3d vAxis;

  vm::vec2d to2D(const vm::vec3d& p) const;
  vm::vec3d to3D(const vm::vec2d& q, double normalOffset = 0.0) const;
};

struct CoplanarPolygonDecomposition
{
  PolygonPlaneFrame frame;
  std::vector<vm::vec2d> outer2D;                    // cleaned CCW outer perimeter
  std::vector<std::vector<vm::vec2d>> convexParts2D; // 1 piece if convex, K pieces if concave
  bool isConvex = false;
};

PolygonPlaneFrame makePolygonPlaneFrame(
  const vm::vec3d& origin, const vm::vec3d& normal);

bool polygonSelfIntersects2D(const std::vector<vm::vec2d>& poly);
bool pointInPolygon2D(const vm::vec2d& pt, const std::vector<vm::vec2d>& poly);

Result<CoplanarPolygonDecomposition> decomposeCoplanarPolygon(
  const std::vector<vm::vec3d>& vertices3D, const vm::vec3d& preferredNormal);

Result<std::vector<Brush>> extrudePolygonToBrushes(
  const CoplanarPolygonDecomposition& decomp,
  double depthMin,
  double depthMax,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  const std::string& materialName,
  const UvAttributes& defaultUvAttribs = UvAttributes{},
  const SurfaceAttributes& defaultSurfaceAttribs = SurfaceAttributes{});

} // namespace tb::mdl

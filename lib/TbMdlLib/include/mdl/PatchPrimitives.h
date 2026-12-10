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
#include "mdl/BezierPatch.h"

#include "vm/bbox.h"
#include "vm/util.h"
#include "vm/vec.h"

#include <cstddef>
#include <string>
#include <vector>

namespace tb::mdl
{
class Brush;

/**
 * Clamps count to an odd integer within [minOdd, maxOdd] (both assumed odd >= 3).
 */
size_t normalizePatchGridSize(
  size_t count, size_t minOdd = 3u, size_t maxOdd = 31u);

/**
 * Creates a single planar Bezier patch oriented perpendicular to `axis` inside `bounds`.
 */
Result<std::vector<BezierPatch>> createPatchSheet(
  const vm::bbox3d& bounds,
  vm::axis::type axis,
  size_t pointRowCount,
  size_t pointColumnCount,
  const std::string& materialName);

/**
 * Creates one or more Bezier patches covering a planar convex polygon oriented along
 * `normal`.
 */
Result<std::vector<BezierPatch>> createPatchFromPolygon(
  const std::vector<vm::vec3d>& vertices,
  const vm::vec3d& normal,
  size_t pointRowCount,
  size_t pointColumnCount,
  const std::string& materialName);

/**
 * Creates 6 native Bezier patches forming the faces of `bounds` with outward normals.
 */
Result<std::vector<BezierPatch>> createPatchCuboid(
  const vm::bbox3d& bounds,
  size_t pointRowCount,
  size_t pointColumnCount,
  const std::string& materialName);

/**
 * Creates a smooth quadratic Bezier cylinder (solid or hollow) inside `bounds` aligned
 * along `axis`.
 */
Result<std::vector<BezierPatch>> createPatchCylinder(
  const vm::bbox3d& bounds,
  vm::axis::type axis,
  size_t pointRowCount,
  size_t pointColumnCount,
  bool hollow,
  double thickness,
  const std::string& materialName);

/**
 * Creates a smooth quadratic Bezier cone (with circular base cap) inside `bounds`
 * aligned along `axis`.
 */
Result<std::vector<BezierPatch>> createPatchCone(
  const vm::bbox3d& bounds,
  vm::axis::type axis,
  size_t pointRowCount,
  size_t pointColumnCount,
  const std::string& materialName);

/**
 * Creates a smooth quadratic Bezier 180-degree arch inside `bounds` aligned along `axis`.
 */
Result<std::vector<BezierPatch>> createPatchArch(
  const vm::bbox3d& bounds,
  vm::axis::type axis,
  size_t pointRowCount,
  size_t pointColumnCount,
  double thickness,
  bool createSpandrel,
  const std::string& materialName);

/**
 * Creates two separable smooth quadratic Bezier hemispheres inside `bounds` with poles
 * along `axis`.
 */
Result<std::vector<BezierPatch>> createPatchUvSphere(
  const vm::bbox3d& bounds,
  vm::axis::type axis,
  size_t pointRowCount,
  size_t pointColumnCount,
  const std::string& materialName);

/**
 * Creates 6 separable watertight smooth quad Bezier patches (spherified cube) inside
 * `bounds` with no pole pinching.
 */
Result<std::vector<BezierPatch>> createPatchQuadSphere(
  const vm::bbox3d& bounds,
  size_t pointRowCount,
  size_t pointColumnCount,
  const std::string& materialName);

/**
 * Converts every face of every brush in `brushes` into Bezier patches.
 */
std::vector<BezierPatch> createPatchesFromBrushes(
  const std::vector<Brush>& brushes,
  size_t pointRowCount,
  size_t pointColumnCount);

} // namespace tb::mdl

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

#include "mdl/BezierPatch.h"

#include <vector>

namespace tb::mdl
{
class Brush;

struct ConvertAndMergeOptions
{
  /**
   * Maximum dihedral angle (in degrees) between adjacent faces that will be welded into
   * the same patch grid. Smooth curved surfaces (e.g. >=6-sided cylinders/cones, arches,
   * terrain) stay welded while sharper corners (e.g. 90-degree box edges) split cleanly.
   */
  double creaseAngleDegrees = 61.0;
};

/**
 * Converts the outer surface of the given brushes into as few Bezier patches as
 * possible.
 *
 * Faces (or parts of faces) that are buried inside another brush or that touch another
 * brush's face back to back are removed, duplicate coplanar faces are kept only once,
 * coplanar neighbouring faces with the same material and compatible UV alignment are
 * merged, and the remaining polygons are cut into quad tiles that are welded into
 * rectangular grids, one patch per grid. For example, the 24 side faces of a 24-sided
 * cylinder or cone become a single 3 x 49 patch.
 *
 * The patches use the same winding as createPatch (see PatchUtils.h): the outward
 * normal of each 3x3 sub-surface is cross(c3 - c0, c1 - c0), where c0, c1, c2 and c3 are
 * its control points at (0, 0), (0, 2), (2, 2) and (2, 0).
 *
 * The given brushes must stay alive during the call; the result does not refer to them.
 */
std::vector<BezierPatch> convertAndMergeBrushesToPatches(
  const std::vector<const Brush*>& brushes,
  const ConvertAndMergeOptions& options = {});
} // namespace tb::mdl

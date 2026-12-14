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

#include "vm/vec.h"

#include <vector>

namespace tb::ui
{

/**
 * Whether this build can compute a patch's in-game collision: only the lit preview build
 * carries the engine's patch code (TB_ENABLE_LIT_PREVIEW).
 */
bool patchCollisionAvailable();

/**
 * The edges of the polygons the game's collision model makes of the patch
 * (CollisionModel_load.cpp ConvertPatch and CreatePatchPolygons), two points an edge, in
 * world space. This is the patch's own collision surface: the world's later trimming
 * against brushes is not applied, and the material's contents are not tested. Empty when
 * the engine code is not in the build or refuses the patch.
 */
std::vector<vm::vec3f> patchCollisionEdges(const mdl::BezierPatch& patch);

/**
 * The explicit subdivisions that match what the game draws for the patch when it has
 * none: the largest per-surface step counts of the automatic draw subdivision, 1 along a
 * straight direction (lit::enginePatchAutomaticSubdivisions). The model's own base,
 * mdl::defaultAutomaticPatchSubdivisions, when the engine code is not in the build or
 * refuses the patch.
 */
mdl::PatchSubdivisions automaticPatchSubdivisions(const mdl::BezierPatch& patch);

} // namespace tb::ui

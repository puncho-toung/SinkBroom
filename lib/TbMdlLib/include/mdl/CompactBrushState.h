/*
 Copyright (C) 2026 NecroGame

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

#include "mdl/BrushFace.h"
#include "mdl/UvCoordSystem.h"

#include "vm/plane.h"
#include "vm/vec.h"

#include <vector>

namespace tb::mdl
{

/**
 * ES S3: a compact per-brush record of exactly the state a pure translation changes --
 * what a save serializes (each face's points, plane and whole UV system) plus the
 * non-serialized state later edits read (the geometry's vertex positions). For a large
 * move's undo, SwapNodeContentsCommand swaps this record with the live brush in place,
 * instead of copying the whole brush (about 0.7 GB a move at 524k brushes, against 4.7 GB
 * for a full copy). MOVE-only; a brush qualifies only when the translation is bitwise
 * lossless, otherwise it falls back to a full copy in the same command.
 */
struct CompactFaceState
{
  BrushFace::Points points;
  vm::plane3d boundary;
  UvCoordSystem uvCoordSystem;
};

struct CompactBrushState
{
  std::vector<CompactFaceState> faces;    // in brush face order
  std::vector<vm::vec3d> vertexPositions; // in geometry vertex iteration order
};

} // namespace tb::mdl

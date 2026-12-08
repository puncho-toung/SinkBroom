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

#include <cstdint>
#include <vector>

namespace tb::mdl
{

/**
 * ES S3 / U: a compact per-brush record of the state a transform changes --
 * what a save serializes (each face's points, plane and whole UV system) plus, for pure
 * lossless translations, vertexPositions; for general transforms (rotate/scale/shear/flip/
 * non-lossless move, with reclipOnSwap = true), the face permutation between old and new
 * clip orders so undo/redo re-clips the stored faces in parallel instead of storing
 * duplicated BrushGeometry / half-edge meshes on the undo stack.
 */
struct CompactFaceState
{
  BrushFace::Points points;
  vm::plane3d boundary;
  UvCoordSystem uvCoordSystem;
};

struct CompactBrushState
{
  std::vector<CompactFaceState> faces;    // in target face order
  std::vector<vm::vec3d> vertexPositions; // in geometry vertex iteration order (translate)
  std::vector<uint16_t> facePermutation;  // current face idx -> target face idx (reclip)
  bool reclipOnSwap = false;
};

} // namespace tb::mdl

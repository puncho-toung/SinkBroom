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

#include "base/Result.h"
#include "mdl/Brush.h"
#include "mdl/MapFormat.h"
#include "mdl/SurfaceAttributes.h"
#include "mdl/UvAttributes.h"

#include "vm/bbox.h"

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace kdl
{
class task_manager;
}

namespace tb::mdl
{
class Map;
struct TerrainGeneration;

/** The materials of the ground: steep tops and all sides take the cliff material. */
struct TerrainMaterials
{
  std::string ground;
  std::string cliff;
};

struct TerrainBuildParams
{
  MapFormat format;
  vm::bbox3d worldBounds;
  UvAttributes uvAttributes;
  SurfaceAttributes surfaceAttributes;
};

TerrainBuildParams terrainBuildParamsForMap(const Map& map);

Result<std::vector<Brush>> buildTerrainBrushes(
  const TerrainBuildParams& params,
  const TerrainGeneration& generation,
  const TerrainMaterials& materials,
  kdl::task_manager& taskManager,
  const std::atomic<bool>* cancelFlag = nullptr,
  const std::function<void(int)>& onProgress = {});

Result<void> insertTerrainBrushes(Map& map, std::vector<Brush> brushes);

/**
 * Makes the generated ground as ordinary brushes in the current layer or group and selects
 * them, in one undo step: a brush for each flat cell, two triangular ones for each other.
 * Materials are projected along the world's axes at the game's default scale, so that they
 * continue from brush to brush.
 */
Result<void> createTerrainBrushes(
  Map& map, const TerrainGeneration& generation, const TerrainMaterials& materials);

} // namespace tb::mdl

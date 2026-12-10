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

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tb::mdl
{

enum class TerrainKind
{
  Flat,
  Noise,
  Plains,
  Hills,
  Dunes,
  Ridges,
  Mesa,
  Terraces,
  Caldera,
  Cavern,
  Fjords,
  Delta,
};

enum class CavernSurface
{
  Floor,
  Ceiling,
  Both,
};

/** How finely the heights are rounded: to 8 units, to 16, or to 16 on every second cell. */
enum class TerrainDetail
{
  Fine,
  Medium,
  Coarse,
};

/**
 * What the Terrain panel sets. All lengths are in units and all heights are absolute. The
 * ground is a function of the world position, so two areas with the same shape settings that
 * share an edge meet exactly.
 */
struct TerrainSettings
{
  // the area, grown to whole cells
  int32_t x = -2048;
  int32_t y = -2048;
  int32_t width = 4096;
  int32_t depth = 4096;
  int32_t cellSize = 128; // 128 or 256
  int32_t bottom = 0;

  TerrainKind kind = TerrainKind::Hills;
  int32_t seed = 1;
  int32_t ground = 256;   // the top where the landform is lowest
  int32_t height = 320;   // how far it rises above that
  int32_t size = 2048;    // the distance between its large features
  double sharpness = 0.0; // 0 rolling, 1 ridged crests
  double erosion = 0.0;   // sharp crests over smooth valleys
  double roughness = 0.67;
  int32_t wind = 37; // dunes: the direction the wind blows toward (0 = +X, 90 = +Y)
  TerrainDetail detail = TerrainDetail::Medium;

  // mesa and terraces
  int32_t levels = 4;
  int32_t levelHeight = 128;
  bool ramps = false;   // ramps between all levels instead of walls
  double breaks = 0.5;  // walls: the share opened into ramps
  double cover = 0.4;   // mesa: about the plateaus' share of the ground

  // caldera
  int32_t rings = 1;       // concentric ridges/rings (1 = single rim, 2..8 = ripples)
  double ringDecay = 0.45; // 0 = equal-height ripples, 1 = outer rings fade sharply

  // cavern
  CavernSurface cavernSurface = CavernSurface::Floor;
  double speleothems = 0.55;     // stalagmite / stalactite density and prominence (0..1)
  int32_t cavernClearance = 384; // vertical gap between floor peak and ceiling tip in Both mode

  // fjords and river delta
  double channelWidth = 0.4; // relative width of carved inlets / channels (0..1)
};

/**
 * Sets the kind and the shape settings it starts with, with the ground above the bottom.
 * Keeps the area and the seed, and a cell size that is not the one the old kind starts with.
 */
void setTerrainPreset(TerrainSettings& settings, TerrainKind kind);

/** The smallest feature size the kind takes at the cell size. */
int32_t terrainMinSize(TerrainKind kind, int32_t cellSize);

/**
 * One square of the ground, cut into two triangles: along south west to north east
 * (diagonal 0) or south east to north west (diagonal 1).
 */
struct TerrainCell
{
  // the tops of each triangle at its terrainTriangleCorners
  std::array<std::array<int32_t, 3>, 2> tops;
  uint8_t diagonal;
  // too steep to walk on
  std::array<bool, 2> steep;

  /** Both triangles lie in one plane, so that one brush makes the cell. */
  bool flat() const;

  bool operator==(const TerrainCell&) const = default;
};

/** The corners (x and y, 0 or 1) of a cell's triangle, counter clockwise from above. */
const std::array<std::array<int32_t, 2>, 3>& terrainTriangleCorners(
  uint8_t diagonal, size_t triangle);

struct TerrainGeneration
{
  int32_t x = 0;
  int32_t y = 0;
  int32_t bottom = 0;
  int32_t cellSize = 128;
  int32_t columns = 0;
  int32_t rows = 0;
  std::vector<TerrainCell> cells; // row by row from the south west
  std::vector<TerrainCell> ceilingCells; // row by row from south west, hanging down from ceilingTop

  std::string error; // why there is no ground; empty if there is
  bool cancelled = false;

  size_t brushCount = 0;
  int32_t minTop = 0;
  int32_t maxTop = 0;
  int32_t ceilingTop = 0;       // flat roof Z for ceilingCells
  int32_t minCeilingBottom = 0; // lowest stalactite tip Z
  int32_t maxCeilingBottom = 0; // highest recessed ceiling Z
  // mesa and terraces: the parts that can be walked without leaving them, in triangles,
  // the largest first
  std::vector<uint32_t> walkableParts;
};

/** Computes the ground. Touches no map, so it may run on any thread. */
TerrainGeneration generateTerrain(
  const TerrainSettings& settings, const std::atomic<bool>* cancel = nullptr);

} // namespace tb::mdl

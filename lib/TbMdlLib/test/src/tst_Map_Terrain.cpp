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

#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_CopyPaste.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/Map_Terrain.h"
#include "mdl/PasteType.h"
#include "mdl/TerrainGenerator.h"
#include "mdl/WorldNode.h"

#include "kd/result.h"

#include "vm/vec.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <map>
#include <tuple>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace tb::mdl
{
namespace
{

constexpr auto AllKinds = {
  TerrainKind::Flat,
  TerrainKind::Noise,
  TerrainKind::Plains,
  TerrainKind::Hills,
  TerrainKind::Dunes,
  TerrainKind::Ridges,
  TerrainKind::Mesa,
  TerrainKind::Terraces,
  TerrainKind::Caldera,
  TerrainKind::Cavern,
  TerrainKind::Fjords,
  TerrainKind::Delta};

auto doom3Config(const double worldSize = 131072.0)
{
  auto config = Doom3BFGFixtureConfig;
  config.worldBounds = vm::bbox3d{worldSize};
  return config;
}

TerrainSettings settingsFor(const TerrainKind kind)
{
  auto settings = TerrainSettings{};
  setTerrainPreset(settings, kind);
  return settings;
}

/** The volume between the bottom and the generated tops. */
double generatedVolume(const TerrainGeneration& g)
{
  auto volume = 0.0;
  for (const auto& cell : g.cells)
  {
    for (const auto& tops : cell.tops)
    {
      volume += (double(tops[0]) + tops[1] + tops[2] - 3.0 * g.bottom) / 3.0 * g.cellSize
                * g.cellSize / 2.0;
    }
  }
  return volume;
}

/** The volume of a brush whose sides are vertical: its tops' footprints times their height. */
double prismVolume(const Brush& brush)
{
  auto volume = 0.0;
  for (const auto& face : brush.faces())
  {
    if (face.normal().z() > 0.01)
    {
      const auto v = face.vertexPositions();
      for (size_t i = 2; i < v.size(); ++i)
      {
        const auto a = v[i - 1] - v[0], b = v[i] - v[0];
        volume += std::abs(a.x() * b.y() - a.y() * b.x()) / 2.0
                  * ((v[0].z() + v[i - 1].z() + v[i].z()) / 3.0 - brush.bounds().min.z());
      }
    }
  }
  return volume;
}

} // namespace

TEST_CASE("Map_Terrain")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create(doom3Config());

  SECTION("every landform becomes selected, plain world brushes")
  {
    const auto kind = GENERATE(values(AllKinds));
    const auto cellSize = GENERATE(128, 256);
    CAPTURE(int(kind), cellSize);

    auto settings = settingsFor(kind);
    settings.cellSize = cellSize;
    settings.size = std::max(settings.size, terrainMinSize(kind, cellSize));
    // not a whole number of cells, and not at one either
    settings.x = -1000;
    settings.y = 500;
    settings.width = 3000;
    settings.depth = 1500;

    const auto generation = generateTerrain(settings);
    REQUIRE(generation.error.empty());
    REQUIRE(createTerrainBrushes(map, generation, {"ground", "cliff"}).is_success());

    const auto& brushNodes = map.selection().brushes;
    CHECK(map.selection().hasOnlyBrushes());
    CHECK(brushNodes.size() == generation.brushCount);
    CHECK(map.worldNode().defaultLayer()->childCount() == generation.brushCount);

    auto volume = 0.0;
    auto onGrid = true;
    auto bounds = brushNodes.front()->logicalBounds();
    for (const auto* brushNode : brushNodes)
    {
      const auto& brush = brushNode->brush();
      volume += prismVolume(brush);
      bounds = vm::merge(bounds, brush.bounds());
      for (const auto& position : brush.vertexPositions())
      {
        onGrid = onGrid && position == vm::round(position);
      }
      for (const auto& face : brush.faces())
      {
        const auto isGround = face.normal().z() > 0.7;
        CHECK(face.materialName() == (isGround ? "ground" : "cliff"));
      }
    }
    CHECK(onGrid);
    CHECK(std::abs(volume - generatedVolume(generation)) < 1e-6 * volume);
    CHECK(bounds.min.x() <= -1000);
    CHECK(bounds.max.x() >= 2000);
    CHECK(bounds.min.y() <= 500);
    CHECK(bounds.max.y() >= 2000);
    CHECK(bounds.min.z() == settings.bottom);
    CHECK(bounds.max.z() == generation.maxTop);

    // one undo step
    map.undoCommand();
    CHECK(map.worldNode().defaultLayer()->childCount() == 0);
    map.redoCommand();
    CHECK(map.selection().brushes.size() == generation.brushCount);
  }

  SECTION("flat ground is one box a cell")
  {
    const auto generation = generateTerrain(settingsFor(TerrainKind::Flat));
    CHECK(generation.columns == 32);
    CHECK(generation.rows == 32);
    CHECK(generation.brushCount == 1024);
    REQUIRE(createTerrainBrushes(map, generation, {"ground", "cliff"}).is_success());
    CHECK(std::ranges::all_of(map.selection().brushes, [](const auto* brushNode) {
      return brushNode->brush().faceCount() == 6
             && brushNode->brush().bounds().size() == vm::vec3d{128, 128, 256};
    }));
  }

  SECTION("the ground material continues from brush to brush")
  {
    const auto kind = GENERATE(
      TerrainKind::Hills, TerrainKind::Dunes, TerrainKind::Ridges, TerrainKind::Mesa);
    const auto generation = generateTerrain(settingsFor(kind));
    REQUIRE(createTerrainBrushes(map, generation, {"ground", "cliff"}).is_success());

    auto uvByPosition = std::map<std::tuple<double, double>, vm::vec2f>{};
    auto seams = 0;
    for (const auto* brushNode : map.selection().brushes)
    {
      for (const auto& face : brushNode->brush().faces())
      {
        if (face.materialName() == "ground")
        {
          for (const auto& position : face.vertexPositions())
          {
            const auto uv = face.uvCoords(position);
            const auto [it, inserted] =
              uvByPosition.emplace(std::tuple{position.x(), position.y()}, uv);
            seams += !inserted && vm::length(it->second - uv) > 0.001f ? 1 : 0;
          }
        }
      }
    }
    CHECK(seams == 0);
  }

  SECTION("areas that share an edge meet")
  {
    const auto kind = GENERATE(values(AllKinds));
    CAPTURE(int(kind));

    auto settings = settingsFor(kind);
    const auto whole = generateTerrain(settings);
    // an odd number of cells, so that the edge lies inside the larger facets of Coarse
    settings.width = 5 * settings.cellSize;
    const auto west = generateTerrain(settings);
    settings.x += settings.width;
    settings.width = 4096 - settings.width;
    const auto east = generateTerrain(settings);

    REQUIRE(west.columns + east.columns == whole.columns);
    for (int32_t row = 0; row < whole.rows; ++row)
    {
      for (int32_t column = 0; column < whole.columns; ++column)
      {
        const auto& part = column < west.columns ? west : east;
        const auto partColumn = column < west.columns ? column : column - west.columns;
        REQUIRE(
          part.cells[size_t(row * part.columns + partColumn)]
          == whole.cells[size_t(row * whole.columns + column)]);
      }
    }
  }

  SECTION("the brushes are unchanged by copy and paste as text, and can be moved")
  {
    const auto generation = generateTerrain(settingsFor(TerrainKind::Hills));
    REQUIRE(createTerrainBrushes(map, generation, {"ground", "cliff"}).is_success());

    const auto text = serializeSelectedNodes(map);
    auto positions = std::vector<std::vector<vm::vec3d>>{};
    for (const auto* brushNode : map.selection().brushes)
    {
      positions.push_back(brushNode->brush().vertexPositions());
    }

    removeSelectedNodes(map);
    REQUIRE(paste(map, text) == PasteType::Node);
    auto pasted = std::vector<std::vector<vm::vec3d>>{};
    for (const auto* brushNode : map.selection().brushes)
    {
      pasted.push_back(brushNode->brush().vertexPositions());
    }
    CHECK(pasted == positions);

    CHECK(translateSelection(map, vm::vec3d{16, -16, 8}));
  }

  SECTION("ground below the bottom is refused")
  {
    auto settings = settingsFor(GENERATE(values(AllKinds)));
    settings.bottom = settings.ground;
    CHECK(!generateTerrain(settings).error.empty());
  }

  SECTION("ground past the edge of the world adds nothing")
  {
    auto smallFixture = MapFixture{};
    auto& smallMap = smallFixture.create(doom3Config(1024.0));
    const auto generation = generateTerrain(settingsFor(TerrainKind::Hills));
    CHECK(createTerrainBrushes(smallMap, generation, {"ground", "cliff"}).is_error());
    CHECK(smallMap.worldNode().defaultLayer()->childCount() == 0);
    CHECK(!smallMap.canUndoCommand());
  }

  SECTION("caldera forms a sunken crater with rim and optional concentric ripple rings")
  {
    auto settings = settingsFor(TerrainKind::Caldera);
    settings.x = -2048;
    settings.y = -2048;
    settings.width = 4096;
    settings.depth = 4096;
    settings.cellSize = 128;
    settings.roughness = 0.0;
    settings.sharpness = 0.0;
    settings.rings = 1;

    const auto singleRing = generateTerrain(settings);
    REQUIRE(singleRing.error.empty());
    const auto cellTopAt = [&](const TerrainGeneration& g, const int32_t worldX, const int32_t worldY) {
      const auto col = (worldX - g.x) / g.cellSize;
      const auto row = (worldY - g.y) / g.cellSize;
      const auto& cell = g.cells[size_t(row) * size_t(g.columns) + size_t(col)];
      return std::max(
        *std::ranges::max_element(cell.tops[0]),
        *std::ranges::max_element(cell.tops[1]));
    };
    const auto centerTop = cellTopAt(singleRing, 0, 0);
    CHECK(singleRing.maxTop > centerTop + 256);

    // Multiple concentric rings create multiple radial peaks with configurable decay
    settings.rings = 3;
    settings.ringDecay = 0.0;
    const auto flatDecay = generateTerrain(settings);
    REQUIRE(flatDecay.error.empty());

    std::vector<int32_t> radialProfile;
    for (int32_t wx = 0; wx < 1920; wx += 128)
    {
      radialProfile.push_back(cellTopAt(flatDecay, wx, 0));
    }
    int peaks = 0;
    for (size_t i = 1; i + 1 < radialProfile.size(); ++i)
    {
      if (radialProfile[i] >= radialProfile[i - 1] && radialProfile[i] > radialProfile[i + 1])
      {
        ++peaks;
      }
    }
    CHECK(peaks >= 2);

    settings.ringDecay = 0.85;
    const auto steepDecay = generateTerrain(settings);
    REQUIRE(steepDecay.error.empty());
    // Outer ring (~x=1408) should sit noticeably lower under steep decay than flat decay
    CHECK(cellTopAt(steepDecay, 1408, 0) < cellTopAt(flatDecay, 1408, 0));
  }

  SECTION("cavern generates stalagmites on floor, inverted stalactites on ceiling, or both with clearance")
  {
    auto floorSettings = settingsFor(TerrainKind::Cavern);
    floorSettings.x = -1024;
    floorSettings.y = -1024;
    floorSettings.width = 2048;
    floorSettings.depth = 2048;
    floorSettings.speleothems = 0.0;
    const auto bareFloor = generateTerrain(floorSettings);
    REQUIRE(bareFloor.error.empty());

    floorSettings.speleothems = 0.85;
    const auto stalagmiteFloor = generateTerrain(floorSettings);
    REQUIRE(stalagmiteFloor.error.empty());
    CHECK(stalagmiteFloor.maxTop > bareFloor.maxTop + 96);

    // Ceiling mode: pure inverted hanging prisms with flat top roof and downward stalactite tips
    auto ceilingSettings = floorSettings;
    ceilingSettings.cavernSurface = CavernSurface::Ceiling;
    const auto ceilingOnly = generateTerrain(ceilingSettings);
    REQUIRE(ceilingOnly.error.empty());
    CHECK(ceilingOnly.cells.empty());
    CHECK(!ceilingOnly.ceilingCells.empty());
    CHECK(ceilingOnly.ceilingTop == ceilingSettings.ground + ceilingSettings.height);
    CHECK(ceilingOnly.minCeilingBottom < ceilingOnly.maxCeilingBottom);
    REQUIRE(createTerrainBrushes(map, ceilingOnly, {"ground", "cliff"}).is_success());
    CHECK(map.selection().brushes.size() == ceilingOnly.brushCount);

    auto invertedVolume = 0.0;
    for (const auto& cell : ceilingOnly.ceilingCells)
    {
      for (const auto& tops : cell.tops)
      {
        invertedVolume +=
          (3.0 * ceilingOnly.ceilingTop - double(tops[0]) - tops[1] - tops[2]) / 3.0
          * ceilingOnly.cellSize * ceilingOnly.cellSize / 2.0;
      }
    }
    auto actualCeilingVolume = 0.0;
    auto ceilingBounds = map.selection().brushes.front()->logicalBounds();
    for (const auto* brushNode : map.selection().brushes)
    {
      const auto& brush = brushNode->brush();
      ceilingBounds = vm::merge(ceilingBounds, brush.bounds());
      for (const auto& face : brush.faces())
      {
        const auto isWalkableSlope = face.normal().z() < -0.7;
        CHECK(face.materialName() == (isWalkableSlope ? "ground" : "cliff"));
        if (face.normal().z() < -0.01)
        {
          const auto v = face.vertexPositions();
          for (size_t i = 2; i < v.size(); ++i)
          {
            const auto a = v[i - 1] - v[0], b = v[i] - v[0];
            actualCeilingVolume +=
              std::abs(a.x() * b.y() - a.y() * b.x()) / 2.0
              * (brush.bounds().max.z() - (v[0].z() + v[i - 1].z() + v[i].z()) / 3.0);
          }
        }
      }
    }
    CHECK(std::abs(actualCeilingVolume - invertedVolume) < 1e-6 * invertedVolume);
    CHECK(ceilingBounds.max.z() == ceilingOnly.ceilingTop);
    CHECK(ceilingBounds.min.z() == ceilingOnly.minCeilingBottom);

    // Split ceiling areas meet seamlessly
    auto westCeiling = ceilingSettings;
    westCeiling.width = 5 * westCeiling.cellSize;
    auto eastCeiling = ceilingSettings;
    eastCeiling.x += westCeiling.width;
    eastCeiling.width = ceilingSettings.width - westCeiling.width;
    const auto westGen = generateTerrain(westCeiling);
    const auto eastGen = generateTerrain(eastCeiling);
    REQUIRE(westGen.columns + eastGen.columns == ceilingOnly.columns);
    for (int32_t row = 0; row < ceilingOnly.rows; ++row)
    {
      for (int32_t column = 0; column < ceilingOnly.columns; ++column)
      {
        const auto& part = column < westGen.columns ? westGen : eastGen;
        const auto partColumn =
          column < westGen.columns ? column : column - westGen.columns;
        REQUIRE(
          part.ceilingCells[size_t(row * part.columns + partColumn)]
          == ceilingOnly.ceilingCells[size_t(row * ceilingOnly.columns + column)]);
      }
    }

    // Both mode: floor + ceiling separated by at least cavernClearance, single undoable command
    map.undoCommand();
    REQUIRE(map.worldNode().defaultLayer()->childCount() == 0);
    auto bothSettings = floorSettings;
    bothSettings.cavernSurface = CavernSurface::Both;
    bothSettings.cavernClearance = 384;
    const auto bothGen = generateTerrain(bothSettings);
    REQUIRE(bothGen.error.empty());
    CHECK(!bothGen.cells.empty());
    CHECK(!bothGen.ceilingCells.empty());
    CHECK(bothGen.minCeilingBottom >= bothGen.maxTop + bothSettings.cavernClearance);
    REQUIRE(createTerrainBrushes(map, bothGen, {"ground", "cliff"}).is_success());
    CHECK(map.selection().brushes.size() == bothGen.brushCount);
    map.undoCommand();
    CHECK(map.worldNode().defaultLayer()->childCount() == 0);
  }

  SECTION("fjords carve deep flat inlets between steep high headlands")
  {
    auto settings = settingsFor(TerrainKind::Fjords);
    settings.x = -2048;
    settings.y = -2048;
    settings.width = 4096;
    settings.depth = 4096;
    settings.channelWidth = 0.25;
    const auto narrow = generateTerrain(settings);
    REQUIRE(narrow.error.empty());

    settings.channelWidth = 0.75;
    const auto wide = generateTerrain(settings);
    REQUIRE(wide.error.empty());

    const auto meanTop = [](const TerrainGeneration& g) {
      double sum = 0.0;
      double count = 0.0;
      for (const auto& cell : g.cells)
      {
        for (const auto& tops : cell.tops)
        {
          for (const auto z : tops)
          {
            sum += z;
            count += 1.0;
          }
        }
      }
      return sum / count;
    };

    CHECK(narrow.minTop <= settings.ground + 64);
    CHECK(narrow.maxTop >= settings.ground + int32_t(0.6 * settings.height));
    CHECK(meanTop(wide) < meanTop(narrow));
  }

  SECTION("river delta carves braided channels sensitive to channel width and flow direction")
  {
    auto settings = settingsFor(TerrainKind::Delta);
    settings.x = -2048;
    settings.y = -2048;
    settings.width = 4096;
    settings.depth = 4096;
    settings.channelWidth = 0.25;
    const auto narrow = generateTerrain(settings);
    REQUIRE(narrow.error.empty());

    settings.channelWidth = 0.75;
    const auto wide = generateTerrain(settings);
    REQUIRE(wide.error.empty());

    auto rotatedSettings = settings;
    rotatedSettings.wind = 110;
    const auto rotated = generateTerrain(rotatedSettings);
    REQUIRE(rotated.error.empty());

    const auto meanTop = [](const TerrainGeneration& g) {
      double sum = 0.0;
      double count = 0.0;
      for (const auto& cell : g.cells)
      {
        for (const auto& tops : cell.tops)
        {
          for (const auto z : tops)
          {
            sum += z;
            count += 1.0;
          }
        }
      }
      return sum / count;
    };

    CHECK(narrow.minTop <= settings.ground + 32);
    CHECK(narrow.maxTop > narrow.minTop + 64);
    CHECK(meanTop(wide) < meanTop(narrow));
    CHECK(rotated.cells != wide.cells);
  }
}

// run by name: the time a large area takes
TEST_CASE("Map_Terrain timing", "[.][terrain-timing]")
{
  const auto extent = GENERATE(8192, 16384, 32768, 65536);
  auto fixture = MapFixture{};
  auto& map = fixture.create(doom3Config());
  auto settings = settingsFor(TerrainKind::Hills);
  settings.x = settings.y = -extent / 2;
  settings.width = settings.depth = extent;

  using Clock = std::chrono::steady_clock;
  const auto ms = [](const auto from, const auto to) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(to - from).count();
  };
  const auto start = Clock::now();
  const auto generation = generateTerrain(settings);
  const auto generated = Clock::now();
  REQUIRE(createTerrainBrushes(map, generation, {"ground", "cliff"}).is_success());
  const auto created = Clock::now();
  map.undoCommand();
  const auto undone = Clock::now();
  std::cout << extent << ": " << generation.brushCount << " brushes, generate "
            << ms(start, generated) << " ms, create " << ms(generated, created)
            << " ms, undo " << ms(created, undone) << " ms\n";
}

} // namespace tb::mdl

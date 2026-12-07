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

#include "mdl/AasAreaEdit.h"
#include "mdl/AasOverlay.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_Nodes.h"
#include "mdl/WorldNode.h"

#include "kd/result.h"

#include <algorithm>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace tb::mdl
{
namespace
{

/** An overlay of one square floor area around (x, y), for a box 48 wide. */
AasOverlay makeOverlay(const float x, const float y, const float z)
{
  auto overlay = AasOverlay{};
  overlay.type = "aas48";
  overlay.stepHeight = 18.0f;
  overlay.barrierHeight = 32.0f;
  overlay.fallHeight = 64.0f;
  overlay.box = vm::bbox3f{vm::vec3f{-24, -24, 0}, vm::vec3f{24, 24, 82}};
  overlay.vertices = {
    {x - 64, y - 64, z}, {x + 64, y - 64, z}, {x + 64, y + 64, z}, {x - 64, y + 64, z}};
  overlay.floorVertexIndices = {0, 1, 2, 3};
  overlay.floors = {AasOverlayFloor{1, 0, 4}};
  overlay.areas.resize(2);
  overlay.areas[1].flags = AasBits::AreaFloor;
  overlay.areas[1].firstFloor = 0;
  overlay.areas[1].floorCount = 1;
  overlay.bounds = vm::bbox3f{overlay.vertices[0], overlay.vertices[2]};
  auto chunk = AasOverlayChunk{};
  chunk.bounds = overlay.bounds;
  chunk.floors = {0};
  overlay.chunks.push_back(std::move(chunk));
  return overlay;
}

} // namespace

TEST_CASE("AasAreaEdit")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create(Doom3BFGFixtureConfig);

  const auto addBrush = [&](const std::vector<vm::vec3d>& points) {
    const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto brush = builder.createBrush(points, "rock") | kdl::value();
    addNodes(map, {{&parentForNodes(map), {new BrushNode{std::move(brush)}}}});
  };
  const auto warns = [&](const float x, const float y, const float z) {
    const auto plan = planAasDelete(map, makeOverlay(x, y, z), {1}, AasEditKind::DeleteAll);
    return std::ranges::any_of(plan.warnings, [](const auto& warning) {
      return warning.text.starts_with("The ground under area 1")
             || warning.text.starts_with("No brush under area 1");
    });
  };

  SECTION("the ground check finds what the box rests on anywhere under it")
  {
    // a peak that is under the box at (x, y), but not under its corners, the middles of its
    // edges or its centre
    const auto [x, y] = GENERATE(std::pair{0.0, 0.0}, std::pair{-700.0, 1330.0});
    addBrush(
      {{x - 256, y - 256, 0},
       {x + 256, y - 256, 0},
       {x + 256, y + 256, 0},
       {x - 256, y + 256, 0},
       {x + 11, y + 7, 128}});
    CHECK(!warns(float(x), float(y), 128.0f));
    CHECK(warns(float(x), float(y), 136.0f));
  }

  SECTION("a solid with a keel counts where only the keel reaches down to the floor")
  {
    addBrush(
      {{-64, 0, 100},
       {64, 0, 100},
       {-64, -64, 228},
       {64, -64, 228},
       {-64, 64, 228},
       {64, 64, 228}});
    CHECK(!warns(0.0f, 0.0f, 110.0f));
  }

  SECTION("a floor without a brush under it warns")
  {
    CHECK(warns(0.0f, 0.0f, 128.0f));
  }
}

} // namespace tb::mdl

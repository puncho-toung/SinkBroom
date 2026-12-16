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

#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/BrushVertexIndex.h"
#include "mdl/CatchConfig.h"
#include "mdl/LockState.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_NodeLocking.h"
#include "mdl/Map_NodeVisibility.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/TransactionScope.h"
#include "mdl/VisibilityState.h"

#include "kd/result.h"

#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>

namespace tb::mdl
{
using namespace Catch::Matchers;

TEST_CASE("BrushVertexIndex")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();
  const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* left = new BrushNode{
    builder.createCuboid(vm::bbox3d{{-64, 0, 0}, {0, 64, 64}}, "m") | kdl::value()};
  auto* right = new BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "m") | kdl::value()};
  auto* far = new BrushNode{
    builder.createCuboid(vm::bbox3d{{512, 512, 0}, {576, 576, 64}}, "m") | kdl::value()};

  // Unbuilt index performs zero work during initial add
  addNodes(map, {{&parentForNodes(map), {left, right, far}}});

  const auto& index = map.brushVertexIndex();
  CHECK(index.isBuilt());

  SECTION("exact and epsilon lookups + rim lock detection")
  {
    const auto sharedTop = vm::vec3d{0, 0, 64};
    CHECK_THAT(
      index.findBrushesAtVertex(sharedTop, 0.0),
      UnorderedEquals(std::vector<BrushNode*>{left, right}));
    CHECK_THAT(
      index.findBrushesAtVertex(sharedTop + vm::vec3d{0.005, 0, 0}, 0.01),
      UnorderedEquals(std::vector<BrushNode*>{left, right}));
    CHECK_THAT(
      index.findBrushesAtVertex(vm::vec3d{-64, 0, 64}, 0.0),
      UnorderedEquals(std::vector<BrushNode*>{left}));

    // Nothing selected -> shared with unselected
    CHECK(index.isVertexSharedWithUnselected(sharedTop, 0.0));

    // Selecting only left still leaves right unselected (rim locked)
    selectNodes(map, {left});
    CHECK(index.isVertexSharedWithUnselected(sharedTop, 0.0));

    // Selecting both clears rim sharing
    selectNodes(map, {right});
    CHECK_FALSE(index.isVertexSharedWithUnselected(sharedTop, 0.0));

    // Hiding or locking `right` deselects it and re-locks the rim vertex
    hideNodes(map, {right});
    CHECK(index.isVertexSharedWithUnselected(sharedTop, 0.0));
    showNodes(map, {right});
    lockNodes(map, {right});
    CHECK(index.isVertexSharedWithUnselected(sharedTop, 0.0));
    unlockNodes(map, {right});
  }

  SECTION("incremental update across add, move, undo, redo, and remove")
  {
    selectNodes(map, {left, right});
    const auto oldCorner = vm::vec3d{-64, 64, 64};
    REQUIRE_THAT(
      index.findBrushesAtVertex(oldCorner, 0.0),
      UnorderedEquals(std::vector<BrushNode*>{left}));

    REQUIRE(
      transformVertices(map, {oldCorner}, vm::translation_matrix(vm::vec3d{0, 0, 32}))
        .success);

    const auto newCorner = vm::vec3d{-64, 64, 96};
    CHECK(index.findBrushesAtVertex(oldCorner, 0.0).empty());
    CHECK_THAT(
      index.findBrushesAtVertex(newCorner, 0.0),
      UnorderedEquals(std::vector<BrushNode*>{left}));

    map.undoCommand();
    CHECK(index.findBrushesAtVertex(newCorner, 0.0).empty());
    CHECK_THAT(
      index.findBrushesAtVertex(oldCorner, 0.0),
      UnorderedEquals(std::vector<BrushNode*>{left}));

    map.redoCommand();
    CHECK_THAT(
      index.findBrushesAtVertex(newCorner, 0.0),
      UnorderedEquals(std::vector<BrushNode*>{left}));

    removeNodes(map, {left});
    CHECK(index.findBrushesAtVertex(newCorner, 0.0).empty());
    CHECK_THAT(
      index.findBrushesAtVertex(vm::vec3d{0, 0, 64}, 0.0),
      UnorderedEquals(std::vector<BrushNode*>{right}));
  }

  SECTION("queryVerticesInBounds clusters coincident vertices")
  {
    selectNodes(map, {left});
    const auto clusters = index.queryVerticesInBounds(
      map.worldNode(), vm::bbox3d{{-8, -8, 56}, {8, 72, 72}}, 0.01);

    REQUIRE(clusters.size() == 2u); // (0,0,64) and (0,64,64)
    for (const auto& cluster : clusters)
    {
      CHECK(cluster.brushes.size() == 2u);
      CHECK(cluster.sharedWithUnselected);
    }
  }

  SECTION("bulk LongRunning transaction suspends incremental updates and rebuilds on commit and cancel")
  {
    auto bulkNodes = std::vector<Node*>{};
    bulkNodes.reserve(260u);
    auto* firstBrush = static_cast<BrushNode*>(nullptr);
    for (int i = 0; i < 260; ++i)
    {
      const auto x = static_cast<double>((i % 16) * 32);
      const auto y = static_cast<double>((i / 16) * 32);
      auto* brushNode = new BrushNode{
        builder.createCuboid(vm::bbox3d{{x, y, 128}, {x + 16, y + 16, 144}}, "m")
        | kdl::value()};
      if (i == 0)
      {
        firstBrush = brushNode;
      }
      bulkNodes.push_back(brushNode);
    }
    addNodes(map, {{&parentForNodes(map), bulkNodes}});
    selectNodes(map, bulkNodes);
    REQUIRE(index.isBuilt());

    map.startTransaction("Bulk Drag", TransactionScope::LongRunning);
    REQUIRE(translateSelection(map, vm::vec3d{16, 0, 0}));
    CHECK_FALSE(index.isBuilt());
    REQUIRE(map.commitTransaction());

    CHECK(index.isBuilt());
    CHECK(index.findBrushesAtVertex(vm::vec3d{0, 0, 128}, 0.0).empty());
    CHECK_THAT(
      index.findBrushesAtVertex(vm::vec3d{16, 0, 128}, 0.0),
      UnorderedEquals(std::vector<BrushNode*>{firstBrush}));

    map.startTransaction("Cancelled Bulk Drag", TransactionScope::LongRunning);
    REQUIRE(translateSelection(map, vm::vec3d{16, 0, 0}));
    CHECK_FALSE(index.isBuilt());
    map.cancelTransaction();

    CHECK(index.isBuilt());
    CHECK_THAT(
      index.findBrushesAtVertex(vm::vec3d{16, 0, 128}, 0.0),
      UnorderedEquals(std::vector<BrushNode*>{firstBrush}));
  }
}

} // namespace tb::mdl

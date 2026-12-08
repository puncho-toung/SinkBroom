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

#include "base/NotifierConnection.h"
#include "gl/Material.h"
#include "gl/MaterialManager.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/BrushStrokeCommand.h"
#include "mdl/CatchConfig.h"
#include "mdl/CommandProcessor.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/NodeWriter.h"
#include "mdl/TransactionScope.h"
#include "mdl/WorldNode.h"

#include "kd/result.h"

#include <sstream>
#include <string>

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace
{

std::string serializeMap(Map& map)
{
  std::stringstream ss;
  NodeWriter{map.worldNode(), ss}.writeMap(map.taskManager());
  return ss.str();
}

} // namespace

TEST_CASE("BrushStrokeCommand")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();
  const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* b1 = new BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "m1") | kdl::value()};
  auto* b2 = new BrushNode{
    builder.createCuboid(vm::bbox3d{{64, 0, 0}, {128, 64, 64}}, "m1") | kdl::value()};
  auto* b3 = new BrushNode{
    builder.createCuboid(vm::bbox3d{{128, 0, 0}, {192, 64, 64}}, "m1") | kdl::value()};

  addNodes(map, {{&parentForNodes(map), {b1, b2, b3}}});
  REQUIRE(map.undoCommandName() != nullptr);
  const auto baseUndoName = *map.undoCommandName();
  const auto preStrokeMap = serializeMap(map);

  const auto* mat = map.materialManager().material("m1");
  const size_t initialUsageCount = mat ? mat->usageCount() : 0u;

  SECTION("deferred multi-step stroke coalesces to one command and restores bytes on undo")
  {
    size_t observableDoneCount = 0u;
    size_t nonObservableDoneCount = 0u;
    NotifierConnection conn;
    conn += map.commandProcessor().transactionDoneNotifier.connect(
      [&](const std::string&, const bool observable, const bool isMod) {
        if (isMod)
        {
          if (observable)
          {
            ++observableDoneCount;
          }
          else
          {
            ++nonObservableDoneCount;
          }
        }
      });

    map.startTransaction("Sculpt", TransactionScope::Deferred);
    constexpr uint64_t strokeId = 42u;

    // Step 1 touches b1 and b2
    auto s1b1 = b1->brush();
    REQUIRE(
      s1b1.transformVertices(map.worldBounds(), {{0, 0, 64}}, vm::translation_matrix(vm::vec3d{0, 0, 8}))
        .is_success());
    auto s1b2 = b2->brush();
    REQUIRE(
      s1b2.transformVertices(map.worldBounds(), {{64, 0, 64}}, vm::translation_matrix(vm::vec3d{0, 0, 8}))
        .is_success());
    REQUIRE(applyBrushStrokeStep(
      map, "Sculpt", strokeId, {{b1, std::move(s1b1)}, {b2, std::move(s1b2)}}, {}));

    // Step 2 touches b1 (already touched!) and b3 (new)
    auto s2b1 = b1->brush();
    REQUIRE(
      s2b1.transformVertices(map.worldBounds(), {{0, 0, 72}}, vm::translation_matrix(vm::vec3d{0, 0, 16}))
        .is_success());
    auto s2b3 = b3->brush();
    REQUIRE(
      s2b3.transformVertices(map.worldBounds(), {{192, 0, 64}}, vm::translation_matrix(vm::vec3d{0, 0, 12}))
        .is_success());
    REQUIRE(applyBrushStrokeStep(
      map, "Sculpt", strokeId, {{b1, std::move(s2b1)}, {b3, std::move(s2b3)}}, {}));

    // Step 3 touches b2 again
    auto s3b2 = b2->brush();
    REQUIRE(
      s3b2.transformVertices(map.worldBounds(), {{64, 0, 72}}, vm::translation_matrix(vm::vec3d{0, 0, 16}))
        .is_success());
    REQUIRE(applyBrushStrokeStep(
      map, "Sculpt", strokeId, {{b2, std::move(s3b2)}}, {}));

    // No observable notifications until outer Deferred transaction commits
    CHECK(observableDoneCount == 0u);
    CHECK(nonObservableDoneCount == 3u);

    REQUIRE(map.commitTransaction());
    CHECK(observableDoneCount == 1u);

    const auto postStrokeMap = serializeMap(map);
    CHECK(postStrokeMap != preStrokeMap);
    CHECK(b1->brush().hasVertex({0, 0, 88}));
    CHECK(b2->brush().hasVertex({64, 0, 88}));
    CHECK(b3->brush().hasVertex({192, 0, 76}));
    if (mat)
    {
      CHECK(mat->usageCount() == initialUsageCount);
    }

    // Single undo restores all three brushes back to exact pre-stroke bytes
    REQUIRE(map.canUndoCommand());
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Sculpt");
    map.undoCommand();
    CHECK(serializeMap(map) == preStrokeMap);
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == baseUndoName); // Coalesced into 1 command!

    map.redoCommand();
    CHECK(serializeMap(map) == postStrokeMap);
    if (mat)
    {
      CHECK(mat->usageCount() == initialUsageCount);
    }

    map.undoCommand();
    CHECK(serializeMap(map) == preStrokeMap);
  }

  SECTION("cancelling a Deferred stroke rolls back and leaves empty undo stack")
  {
    map.startTransaction("Sculpt", TransactionScope::Deferred);
    auto b1Copy = b1->brush();
    REQUIRE(
      b1Copy.transformVertices(map.worldBounds(), {{0, 0, 64}}, vm::translation_matrix(vm::vec3d{0, 0, 8}))
        .is_success());
    REQUIRE(applyBrushStrokeStep(map, "Sculpt", 77u, {{b1, std::move(b1Copy)}}, {}));
    CHECK(b1->brush().hasVertex({0, 0, 72}));

    map.cancelTransaction();
    CHECK(serializeMap(map) == preStrokeMap);
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == baseUndoName);
    CHECK_FALSE(map.canRedoCommand());
  }
}

} // namespace tb::mdl

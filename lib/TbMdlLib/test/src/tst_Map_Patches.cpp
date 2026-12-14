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

#include "mdl/BezierPatch.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/GroupNode.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Patches.h"
#include "mdl/Map_Selection.h"
#include "mdl/NodeWriter.h"
#include "mdl/PatchNode.h"
#include "mdl/PatchUtils.h"
#include "mdl/TestFactory.h"
#include "mdl/WorldNode.h"

#include "kd/ranges/concat_view.h"
#include "kd/ranges/to.h"
#include "kd/result.h"
#include "kd/task_manager.h"

#include "vm/mat_ext.h"

#include <fmt/format.h>

#include <sstream>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_range_equals.hpp>

namespace tb::mdl
{

TEST_CASE("Map_Patches")
{
  using namespace Catch::Matchers;

  auto fixture = MapFixture{};

  SECTION("convertSelectionToPatches")
  {
    auto& map = fixture.create();

    const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new BrushNode{builder.createCube(64.0, "material") | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode}}});

    const auto firstFaceIndex = brushNode->brush().findFace(vm::vec3d{0, 0, 1});
    const auto secondFaceIndex = brushNode->brush().findFace(vm::vec3d{1, 0, 0});
    REQUIRE(firstFaceIndex);
    REQUIRE(secondFaceIndex);

    const auto firstFaceHandle = BrushFaceHandle{brushNode, *firstFaceIndex};
    const auto secondFaceHandle = BrushFaceHandle{brushNode, *secondFaceIndex};
    selectBrushFaces(map, {firstFaceHandle, secondFaceHandle});

    const auto expectedPatches = kdl::views::concat(
                                   createPatch(firstFaceHandle.face(), 3, 3),
                                   createPatch(secondFaceHandle.face(), 3, 3))
                                 | kdl::ranges::to<std::vector>();

    convertSelectionToPatches(map, 3, 3);

    CHECK(brushNode->parent() == nullptr);

    const auto& selection = map.selection();
    CHECK(selection.hasOnlyPatches());

    const auto actualPatches =
      selection.patches
      | std::views::transform([](const auto* patchNode) { return patchNode->patch(); });

    CHECK_THAT(actualPatches, UnorderedRangeEquals(expectedPatches));
  }

  SECTION("resamplePatches")
  {
    auto& map = fixture.create();

    GIVEN("No patches are selected")
    {
      auto* patchNode = createPatchNode();
      addNodes(map, {{&parentForNodes(map), {patchNode}}});

      const auto originalControlPoints = patchNode->patch().controlPoints();

      WHEN("The patches are resampled")
      {
        CHECK(resamplePatches(map, 3, 5));

        THEN("The patch is not changed")
        {
          CHECK(patchNode->patch().controlPoints() == originalControlPoints);
        }
      }
    }

    GIVEN("One selected and one unselected patch")
    {
      auto* patchNode1 = createPatchNode();
      auto* patchNode2 = createPatchNode();
      addNodes(map, {{&parentForNodes(map), {patchNode1, patchNode2}}});
      selectNodes(map, {patchNode1});

      const auto patch2OriginalControlPoints = patchNode2->patch().controlPoints();

      WHEN("The patches are resampled")
      {
        CHECK(resamplePatches(map, 3, 5));

        THEN("Only the selected patch is resampled")
        {
          CHECK(patchNode1->patch().pointRowCount() == 3);
          CHECK(patchNode1->patch().pointColumnCount() == 5);

          CHECK(patchNode2->patch().controlPoints() == patch2OriginalControlPoints);
        }
      }
    }

    GIVEN("Two selected patches")
    {
      auto* patchNode1 = createPatchNode();
      auto* patchNode2 = createPatchNode();
      addNodes(map, {{&parentForNodes(map), {patchNode1, patchNode2}}});
      selectNodes(map, {patchNode1, patchNode2});

      WHEN("The patches are resampled")
      {
        CHECK(resamplePatches(map, 3, 5));

        THEN("Both patches are resampled to the new point counts")
        {
          CHECK(patchNode1->patch().pointRowCount() == 3);
          CHECK(patchNode1->patch().pointColumnCount() == 5);
          CHECK(patchNode2->patch().pointRowCount() == 3);
          CHECK(patchNode2->patch().pointColumnCount() == 5);
        }

        AND_WHEN("The resampling is undone")
        {
          map.undoCommand();

          THEN("Both patches are restored to their original point counts")
          {
            CHECK(patchNode1->patch().pointRowCount() == 3);
            CHECK(patchNode1->patch().pointColumnCount() == 3);
            CHECK(patchNode2->patch().pointRowCount() == 3);
            CHECK(patchNode2->patch().pointColumnCount() == 3);
          }

          AND_WHEN("The resampling is redone")
          {
            map.redoCommand();

            THEN("Both patches are resampled again")
            {
              CHECK(patchNode1->patch().pointRowCount() == 3);
              CHECK(patchNode1->patch().pointColumnCount() == 5);
              CHECK(patchNode2->patch().pointRowCount() == 3);
              CHECK(patchNode2->patch().pointColumnCount() == 5);
            }
          }
        }
      }
    }
  }

  SECTION("transformControlPoints")
  {
    auto& map = fixture.create();

    GIVEN("Two selected patches and no patch has any of the given control points")
    {
      auto* patchNode1 = createPatchNode();
      auto* patchNode2 = createPatchNode();
      addNodes(map, {{&parentForNodes(map), {patchNode1, patchNode2}}});
      selectNodes(map, {patchNode1, patchNode2});

      const auto patch1OriginalControlPoints = patchNode1->patch().controlPoints();
      const auto patch2OriginalControlPoints = patchNode2->patch().controlPoints();
      const auto patch1OriginalBounds = patchNode1->patch().bounds();
      const auto patch2OriginalBounds = patchNode2->patch().bounds();

      WHEN("Control points are transformed")
      {
        CHECK(transformControlPoints(
          map, {{100, 100, 100}}, vm::translation_matrix(vm::vec3d{2, 0, 0})));

        THEN("Neither patch changes and bounds stay the same")
        {
          CHECK(patchNode1->patch().controlPoints() == patch1OriginalControlPoints);
          CHECK(patchNode2->patch().controlPoints() == patch2OriginalControlPoints);
          CHECK(patchNode1->patch().bounds() == patch1OriginalBounds);
          CHECK(patchNode2->patch().bounds() == patch2OriginalBounds);
        }
      }
    }

    GIVEN("Two selected patches and only one patch has one of the given control points")
    {
      auto* patchNode1 = createPatchNode();

      // clang-format off
      auto* patchNode2 = new PatchNode{BezierPatch{3, 3, {
        {10, 0, 0}, {11, 0, 1}, {12, 0, 0},
        {10, 1, 1}, {11, 1, 2}, {12, 1, 1},
        {10, 2, 0}, {11, 2, 1}, {12, 2, 0},
      }, "material"}};
      // clang-format on

      addNodes(map, {{&parentForNodes(map), {patchNode1, patchNode2}}});
      selectNodes(map, {patchNode1, patchNode2});

      const auto patch2OriginalControlPoints = patchNode2->patch().controlPoints();
      const auto patch2OriginalBounds = patchNode2->patch().bounds();

      WHEN("Control points are transformed")
      {
        CHECK(transformControlPoints(
          map, {{1, 1, 2}}, vm::translation_matrix(vm::vec3d{2, 0, 0})));

        THEN("Only the matching patch is updated and its bounds are updated")
        {
          CHECK(patchNode1->patch().controlPoint(1, 1).xyz() == vm::vec3d{3, 1, 2});
          CHECK(patchNode1->patch().bounds() == vm::bbox3d{{0, 0, 0}, {3, 2, 2}});

          CHECK(patchNode2->patch().controlPoints() == patch2OriginalControlPoints);
          CHECK(patchNode2->patch().bounds() == patch2OriginalBounds);
        }
      }
    }

    GIVEN("Two selected patches sharing the same control point")
    {
      auto* patchNode1 = createPatchNode();
      auto* patchNode2 = createPatchNode();
      addNodes(map, {{&parentForNodes(map), {patchNode1, patchNode2}}});
      selectNodes(map, {patchNode1, patchNode2});

      WHEN("Control points are transformed")
      {
        CHECK(transformControlPoints(
          map, {{1, 1, 2}}, vm::translation_matrix(vm::vec3d{2, 0, 0})));

        THEN("Both patches are updated and bounds are updated")
        {
          CHECK(patchNode1->patch().controlPoint(1, 1).xyz() == vm::vec3d{3, 1, 2});
          CHECK(patchNode2->patch().controlPoint(1, 1).xyz() == vm::vec3d{3, 1, 2});
          CHECK(patchNode1->patch().bounds() == vm::bbox3d{{0, 0, 0}, {3, 2, 2}});
          CHECK(patchNode2->patch().bounds() == vm::bbox3d{{0, 0, 0}, {3, 2, 2}});
        }

        AND_WHEN("The transformation is undone")
        {
          map.undoCommand();

          THEN("Both patches are restored")
          {
            CHECK(patchNode1->patch().controlPoint(1, 1).xyz() == vm::vec3d{1, 1, 2});
            CHECK(patchNode2->patch().controlPoint(1, 1).xyz() == vm::vec3d{1, 1, 2});
            CHECK(patchNode1->patch().bounds() == vm::bbox3d{{0, 0, 0}, {2, 2, 2}});
            CHECK(patchNode2->patch().bounds() == vm::bbox3d{{0, 0, 0}, {2, 2, 2}});
          }

          AND_WHEN("The transformation is redone")
          {
            map.redoCommand();

            THEN("Both patches are transformed again")
            {
              CHECK(patchNode1->patch().controlPoint(1, 1).xyz() == vm::vec3d{3, 1, 2});
              CHECK(patchNode2->patch().controlPoint(1, 1).xyz() == vm::vec3d{3, 1, 2});
              CHECK(patchNode1->patch().bounds() == vm::bbox3d{{0, 0, 0}, {3, 2, 2}});
              CHECK(patchNode2->patch().bounds() == vm::bbox3d{{0, 0, 0}, {3, 2, 2}});
            }
          }
        }
      }
    }
  }

  SECTION("setPatchMaterial")
  {
    auto& map = fixture.create();

    SECTION("Sets the material of a selected patch")
    {
      auto* patchNode = createPatchNode("some_material");
      addNodes(map, {{&parentForNodes(map), {patchNode}}});
      selectNodes(map, {patchNode});

      CHECK(setPatchMaterial(map, "new_material"));
      CHECK(patchNode->patch().materialName() == "new_material");

      SECTION("Undo and redo")
      {
        map.undoCommand();
        CHECK(patchNode->patch().materialName() == "some_material");

        map.redoCommand();
        CHECK(patchNode->patch().materialName() == "new_material");
      }
    }

    SECTION("Does nothing when nothing is selected")
    {
      auto* patchNode = createPatchNode("some_material");
      addNodes(map, {{&parentForNodes(map), {patchNode}}});

      CHECK(setPatchMaterial(map, "new_material"));
      CHECK(patchNode->patch().materialName() == "some_material");
    }
  }

  SECTION("patch subdivisions")
  {
    auto& map = fixture.create(Doom3BFGFixtureConfig);
    REQUIRE(map.worldNode().mapFormat() == MapFormat::Doom3_Valve);

    auto taskManager = kdl::task_manager{};
    const auto writeMap = [&]() {
      auto str = std::stringstream{};
      auto writer = NodeWriter{map.worldNode(), str};
      writer.writeMap(taskManager);
      return str.str();
    };
    const auto mapHas = [&](const std::string& text) {
      return writeMap().find(text) != std::string::npos;
    };
    const auto patchDef2Text = std::string{"patchDef2\n{\n\"material\"\n( 3 3 0 0 0 )\n"};
    const auto patchDef3Text = [](const size_t h, const size_t v) {
      return fmt::format("patchDef3\n{{\n\"material\"\n( 3 3 {} {} 0 0 0 )\n", h, v);
    };
    const auto lastUndoName = [&]() {
      const auto* name = map.undoCommandName();
      return name ? *name : std::string{};
    };

    auto* patchNode1 = createPatchNode();
    auto* patchNode2 = createPatchNode();
    addNodes(map, {{&parentForNodes(map), {patchNode1, patchNode2}}});

    REQUIRE(patchNode1->patch().explicitSubdivisions() == std::nullopt);
    CHECK(mapHas(patchDef2Text));
    CHECK(!mapHas("patchDef3"));

    SECTION("consecutive commands on the same patches collate, as invertPatches does")
    {
      // SwapNodeContentsCommand::doCollateWith merges a swap of the same nodes into the
      // preceding one within the collation interval, whatever the names: two calls in a
      // row are one undo step, as two "Invert Patch Facing" in a row are
      // the editor's default (CommandProcessor's constructor); MapFixture turns it off
      map.setIsCommandCollationEnabled(true);
      selectNodes(map, {patchNode1});
      const auto original = patchNode1->patch();

      CHECK(invertPatches(map));
      CHECK(invertPatches(map));
      CHECK(lastUndoName() == "Invert Patch Facing");
      map.undoCommand();
      CHECK(patchNode1->patch() == original);
      CHECK(lastUndoName() != "Invert Patch Facing");

      CHECK(adjustPatchSubdivisions(map, 1));
      CHECK(adjustPatchSubdivisions(map, 1));
      CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{6, 6});
      CHECK(lastUndoName() == "Increase Patch Subdivisions");
      map.undoCommand();
      CHECK(patchNode1->patch().explicitSubdivisions() == std::nullopt);

      CHECK(setPatchSubdivisions(map, PatchSubdivisions{5, 7}));
      CHECK(adjustPatchSubdivisions(map, -1));
      CHECK(setPatchSubdivisionAxis(map, PatchSubdivisionAxis::Horizontal, 9));
      CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{9, 6});
      // the merged step keeps the first command's name
      CHECK(lastUndoName() == "Set Patch Subdivisions");
      map.undoCommand();
      CHECK(patchNode1->patch().explicitSubdivisions() == std::nullopt);
    }

    // below, as MapFixture leaves it, collation is off: every call is its own undo step
    map.setIsCommandCollationEnabled(false);

    SECTION("nothing selected: false and no command")
    {
      const auto undoName = lastUndoName();
      CHECK(!setPatchSubdivisions(map, PatchSubdivisions{5, 7}));
      CHECK(!setPatchSubdivisions(map, std::nullopt));
      CHECK(!setPatchSubdivisionAxis(map, PatchSubdivisionAxis::Horizontal, 5));
      CHECK(!adjustPatchSubdivisions(map, 1));
      CHECK(lastUndoName() == undoName);
      CHECK(patchNode1->patch().explicitSubdivisions() == std::nullopt);
    }

    SECTION("with one selected patch")
    {
      selectNodes(map, {patchNode1});

      SECTION("set, undo and redo")
      {
        CHECK(setPatchSubdivisions(map, PatchSubdivisions{5, 7}));
        CHECK(lastUndoName() == "Set Patch Subdivisions");
        CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{5, 7});
        CHECK(patchNode2->patch().explicitSubdivisions() == std::nullopt);
        CHECK(mapHas(patchDef3Text(5, 7)));
        CHECK(mapHas(patchDef2Text));
        // the display grid follows: 5 steps across the rows, 7 across the columns
        CHECK(patchNode1->grid().pointRowCount == 6u);
        CHECK(patchNode1->grid().pointColumnCount == 8u);

        map.undoCommand();
        CHECK(patchNode1->patch().explicitSubdivisions() == std::nullopt);
        CHECK(!mapHas("patchDef3"));
        // no provider in these tests: the default 8 a surface again
        CHECK(patchNode1->grid().pointRowCount == 9u);
        CHECK(patchNode1->grid().pointColumnCount == 9u);

        map.redoCommand();
        CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{5, 7});
        CHECK(mapHas(patchDef3Text(5, 7)));
        CHECK(patchNode1->grid().pointRowCount == 6u);

        SECTION("setting the same counts again is no change and stores nothing")
        {
          CHECK(!setPatchSubdivisions(map, PatchSubdivisions{5, 7}));
          CHECK(!setPatchSubdivisionAxis(map, PatchSubdivisionAxis::Vertical, 7));
          CHECK(!adjustPatchSubdivisions(map, 0));
          // one undo takes back the set itself: nothing was stored after it
          map.undoCommand();
          CHECK(patchNode1->patch().explicitSubdivisions() == std::nullopt);
        }

        SECTION("clear, undo and redo")
        {
          CHECK(setPatchSubdivisions(map, std::nullopt));
          CHECK(patchNode1->patch().explicitSubdivisions() == std::nullopt);
          CHECK(mapHas(patchDef2Text));
          CHECK(!mapHas("patchDef3"));

          map.undoCommand();
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{5, 7});
          CHECK(mapHas(patchDef3Text(5, 7)));

          map.redoCommand();
          CHECK(patchNode1->patch().explicitSubdivisions() == std::nullopt);
          CHECK(!mapHas("patchDef3"));
        }

        SECTION("axis value 0 clamps to 1, it never clears")
        {
          CHECK(setPatchSubdivisionAxis(map, PatchSubdivisionAxis::Vertical, 0));
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{5, 1});
          CHECK(mapHas(patchDef3Text(5, 1)));
        }

        SECTION("one axis of an explicit patch keeps the other count")
        {
          CHECK(setPatchSubdivisionAxis(map, PatchSubdivisionAxis::Horizontal, 9));
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{9, 7});
          CHECK(setPatchSubdivisionAxis(map, PatchSubdivisionAxis::Vertical, 2));
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{9, 2});
          CHECK(mapHas(patchDef3Text(9, 2)));
          CHECK(!setPatchSubdivisionAxis(map, PatchSubdivisionAxis::Vertical, 2));
        }

        SECTION("adjust an explicit patch, undo and redo")
        {
          CHECK(adjustPatchSubdivisions(map, 1));
          CHECK(lastUndoName() == "Increase Patch Subdivisions");
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{6, 8});
          CHECK(mapHas(patchDef3Text(6, 8)));

          CHECK(adjustPatchSubdivisions(map, -1));
          CHECK(lastUndoName() == "Decrease Patch Subdivisions");
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{5, 7});

          map.undoCommand();
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{6, 8});
          map.undoCommand();
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{5, 7});
          map.redoCommand();
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{6, 8});
        }
      }

      SECTION("clearing an automatic patch and delta 0 are no change")
      {
        const auto undoName = lastUndoName();
        CHECK(!setPatchSubdivisions(map, std::nullopt));
        CHECK(!adjustPatchSubdivisions(map, 0));
        CHECK(lastUndoName() == undoName);
        CHECK(patchNode1->patch().explicitSubdivisions() == std::nullopt);
      }

      SECTION("set clamps to 1..MaxPatchSubdivisions")
      {
        CHECK(setPatchSubdivisions(map, PatchSubdivisions{0, 100}));
        CHECK(
          patchNode1->patch().explicitSubdivisions()
          == PatchSubdivisions{1, MaxPatchSubdivisions});
        CHECK(mapHas(patchDef3Text(1, 64)));

        CHECK(setPatchSubdivisionAxis(map, PatchSubdivisionAxis::Horizontal, 1000));
        CHECK(
          patchNode1->patch().explicitSubdivisions()
          == PatchSubdivisions{MaxPatchSubdivisions, MaxPatchSubdivisions});
      }

      SECTION("adjust clamps to 1..MaxPatchSubdivisions")
      {
        REQUIRE(setPatchSubdivisions(map, PatchSubdivisions{1, 1}));
        CHECK(adjustPatchSubdivisions(map, -1) == false);
        CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{1, 1});
        // nothing stored: one undo takes back the set
        map.undoCommand();
        CHECK(patchNode1->patch().explicitSubdivisions() == std::nullopt);

        REQUIRE(setPatchSubdivisions(map, PatchSubdivisions{64, 64}));
        CHECK(adjustPatchSubdivisions(map, 1) == false);
        CHECK(!setPatchSubdivisionAxis(map, PatchSubdivisionAxis::Vertical, 1000));
        map.undoCommand();
        CHECK(patchNode1->patch().explicitSubdivisions() == std::nullopt);

        // one count at a bound still moves the other
        REQUIRE(setPatchSubdivisions(map, PatchSubdivisions{1, 64}));
        CHECK(adjustPatchSubdivisions(map, -1));
        CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{1, 63});

        REQUIRE(setPatchSubdivisions(map, PatchSubdivisions{2, 64}));
        CHECK(adjustPatchSubdivisions(map, -5));
        CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{1, 59});
        CHECK(adjustPatchSubdivisions(map, 100));
        CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{64, 64});
      }

      SECTION("one axis of an automatic patch")
      {
        SECTION("without an automatic function the other count is the default")
        {
          CHECK(setPatchSubdivisionAxis(map, PatchSubdivisionAxis::Horizontal, 9));
          CHECK(
            patchNode1->patch().explicitSubdivisions()
            == PatchSubdivisions{9, DefaultPatchSubdivisions.vertical});
          CHECK(mapHas(patchDef3Text(9, 4)));
        }

        SECTION("the automatic function gives the other count")
        {
          const auto automatic = [](const BezierPatch& patch) {
            CHECK(!patch.explicitSubdivisions());
            return PatchSubdivisions{11, 13};
          };
          CHECK(setPatchSubdivisionAxis(map, PatchSubdivisionAxis::Vertical, 2, automatic));
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{11, 2});

          map.undoCommand();
          CHECK(patchNode1->patch().explicitSubdivisions() == std::nullopt);
          CHECK(mapHas(patchDef2Text));
        }
      }

      SECTION("adjust an automatic patch")
      {
        SECTION("without an automatic function it starts from the default")
        {
          CHECK(adjustPatchSubdivisions(map, -1));
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{3, 3});
          CHECK(mapHas(patchDef3Text(3, 3)));
        }

        SECTION("it starts from the automatic function, clamped")
        {
          const auto automatic = [](const BezierPatch&) {
            return PatchSubdivisions{0, 99};
          };
          CHECK(adjustPatchSubdivisions(map, 1, automatic));
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{2, 64});

          map.undoCommand();
          CHECK(patchNode1->patch().explicitSubdivisions() == std::nullopt);
          map.redoCommand();
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{2, 64});
        }

        SECTION("at the top it still becomes explicit")
        {
          const auto automatic = [](const BezierPatch&) {
            return PatchSubdivisions{64, 64};
          };
          CHECK(adjustPatchSubdivisions(map, 1, automatic));
          CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{64, 64});
        }
      }
    }

    SECTION("straight directions")
    {
      // a quarter arch: straight across its rows (y = 64 r), bent across its columns
      // clang-format off
      const auto arch = BezierPatch{3, 3, {
        {0, 0, 0},   {0, 0, 64},   {64, 0, 64},
        {0, 64, 0},  {0, 64, 64},  {64, 64, 64},
        {0, 128, 0}, {0, 128, 64}, {64, 128, 64} }, "material"};
      // a flat sheet with one interior point raised by height
      const auto sheet = [](const double height) {
        return BezierPatch{3, 3, {
          {0, 0, 0},  {32, 0, 0},       {64, 0, 0},
          {0, 32, 0}, {32, 32, height}, {64, 32, 0},
          {0, 64, 0}, {32, 64, 0},      {64, 64, 0} }, "material"};
      };
      // 5 rows × 3 columns: across the rows one bent span (rows 0-2) and one straight
      // span (rows 2-4); each row is straight
      const auto mixed = BezierPatch{5, 3, {
        {0, 0, 0},   {32, 0, 0},   {64, 0, 0},
        {0, 32, 16}, {32, 32, 16}, {64, 32, 16},
        {0, 64, 0},  {32, 64, 0},  {64, 64, 0},
        {0, 96, 0},  {32, 96, 0},  {64, 96, 0},
        {0, 128, 0}, {32, 128, 0}, {64, 128, 0} }, "material"};
      // clang-format on

      SECTION("patchIsStraightAlong")
      {
        CHECK(patchIsStraightAlong(arch, PatchSubdivisionAxis::Horizontal));
        CHECK(!patchIsStraightAlong(arch, PatchSubdivisionAxis::Vertical));

        CHECK(!patchIsStraightAlong(sheet(8), PatchSubdivisionAxis::Horizontal));
        CHECK(!patchIsStraightAlong(sheet(8), PatchSubdivisionAxis::Vertical));
        // within 0.2 units counts as straight
        CHECK(patchIsStraightAlong(sheet(0.1), PatchSubdivisionAxis::Horizontal));
        CHECK(patchIsStraightAlong(sheet(0.1), PatchSubdivisionAxis::Vertical));
        CHECK(patchIsStraightAlong(sheet(0), PatchSubdivisionAxis::Horizontal));

        CHECK(!patchIsStraightAlong(mixed, PatchSubdivisionAxis::Horizontal));
        CHECK(patchIsStraightAlong(mixed, PatchSubdivisionAxis::Vertical));

        // coinciding ends: the middle point's distance to that point
        // clang-format off
        const auto pinched = BezierPatch{3, 3, {
          {0, 0, 0}, {0, 0, 0},   {0, 0, 0},
          {0, 1, 0}, {0, 1, 0.1}, {0, 1, 0},
          {0, 0, 0}, {0, 0, 0},   {0, 0, 0} }, "material"};
        // clang-format on
        CHECK(!patchIsStraightAlong(pinched, PatchSubdivisionAxis::Horizontal));
        CHECK(patchIsStraightAlong(pinched, PatchSubdivisionAxis::Vertical));
      }

      SECTION("defaultAutomaticPatchSubdivisions")
      {
        CHECK(
          defaultAutomaticPatchSubdivisions(arch)
          == PatchSubdivisions{1, DefaultPatchSubdivisions.vertical});
        CHECK(defaultAutomaticPatchSubdivisions(sheet(0)) == PatchSubdivisions{1, 1});
        CHECK(defaultAutomaticPatchSubdivisions(sheet(8)) == DefaultPatchSubdivisions);
        CHECK(
          defaultAutomaticPatchSubdivisions(mixed)
          == PatchSubdivisions{DefaultPatchSubdivisions.horizontal, 1});
        // an explicit patch's own counts do not matter
        auto explicitArch = arch;
        explicitArch.setExplicitSubdivisions(PatchSubdivisions{7, 7});
        CHECK(
          defaultAutomaticPatchSubdivisions(explicitArch)
          == defaultAutomaticPatchSubdivisions(arch));
      }

      SECTION("Increase on an automatic arch steps only the bent direction")
      {
        auto* archNode = new PatchNode{arch};
        addNodes(map, {{&parentForNodes(map), {archNode}}});
        selectNodes(map, {archNode});

        SECTION("with the automatic function")
        {
          const auto automatic = [](const BezierPatch&) { return PatchSubdivisions{1, 8}; };
          CHECK(adjustPatchSubdivisions(map, 1, automatic));
          CHECK(archNode->patch().explicitSubdivisions() == PatchSubdivisions{1, 9});
        }

        SECTION("without it the base is 1 along the straight direction, else the default")
        {
          CHECK(adjustPatchSubdivisions(map, 1));
          CHECK(
            archNode->patch().explicitSubdivisions()
            == PatchSubdivisions{1, DefaultPatchSubdivisions.vertical + 1});
          CHECK(mapHas(patchDef3Text(1, 5)));

          map.undoCommand();
          CHECK(archNode->patch().explicitSubdivisions() == std::nullopt);
        }

        SECTION("one axis takes the same base for the other count")
        {
          CHECK(setPatchSubdivisionAxis(map, PatchSubdivisionAxis::Vertical, 6));
          CHECK(archNode->patch().explicitSubdivisions() == PatchSubdivisions{1, 6});
        }

        SECTION("an explicit straight count is left as it is")
        {
          REQUIRE(setPatchSubdivisions(map, PatchSubdivisions{3, 3}));
          CHECK(adjustPatchSubdivisions(map, -1));
          CHECK(archNode->patch().explicitSubdivisions() == PatchSubdivisions{3, 2});
        }
      }

      SECTION("Increase and Decrease on a fully flat explicit patch do nothing")
      {
        auto* flatNode = new PatchNode{sheet(0)};
        addNodes(map, {{&parentForNodes(map), {flatNode}}});
        selectNodes(map, {flatNode});
        REQUIRE(setPatchSubdivisions(map, PatchSubdivisions{4, 4}));

        CHECK(!adjustPatchSubdivisions(map, 1));
        CHECK(!adjustPatchSubdivisions(map, -1));
        CHECK(flatNode->patch().explicitSubdivisions() == PatchSubdivisions{4, 4});

        // nothing stored: one undo takes back the set
        map.undoCommand();
        CHECK(flatNode->patch().explicitSubdivisions() == std::nullopt);

        // an automatic flat patch stays automatic
        CHECK(!adjustPatchSubdivisions(map, 1));
        CHECK(flatNode->patch().explicitSubdivisions() == std::nullopt);
      }
    }

    SECTION("two selected patches, one step; only the changed patch is touched")
    {
      selectNodes(map, {patchNode1});
      REQUIRE(setPatchSubdivisions(map, PatchSubdivisions{5, 7}));
      selectNodes(map, {patchNode2});
      REQUIRE(map.selection().allPatches().size() == 2);

      CHECK(setPatchSubdivisions(map, PatchSubdivisions{5, 7}));
      CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{5, 7});
      CHECK(patchNode2->patch().explicitSubdivisions() == PatchSubdivisions{5, 7});
      CHECK(!mapHas("patchDef2"));

      CHECK(adjustPatchSubdivisions(map, 2));
      CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{7, 9});
      CHECK(patchNode2->patch().explicitSubdivisions() == PatchSubdivisions{7, 9});

      map.undoCommand();
      CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{5, 7});
      CHECK(patchNode2->patch().explicitSubdivisions() == PatchSubdivisions{5, 7});

      map.undoCommand();
      CHECK(patchNode1->patch().explicitSubdivisions() == PatchSubdivisions{5, 7});
      CHECK(patchNode2->patch().explicitSubdivisions() == std::nullopt);
    }

    SECTION("a patch in a linked group changes its linked copy")
    {
      selectNodes(map, {patchNode1});
      auto* groupNode1 = groupSelectedNodes(map, "group");
      REQUIRE(groupNode1 != nullptr);
      auto* groupNode2 = createLinkedDuplicate(map);
      REQUIRE(groupNode2 != nullptr);

      deselectAll(map);
      openGroup(map, *groupNode1);
      selectNodes(map, {patchNode1});

      CHECK(setPatchSubdivisions(map, PatchSubdivisions{3, 6}));

      auto* linkedPatchNode = dynamic_cast<PatchNode*>(groupNode2->children().front());
      REQUIRE(linkedPatchNode != nullptr);
      CHECK(linkedPatchNode->patch().explicitSubdivisions() == PatchSubdivisions{3, 6});

      map.undoCommand();
      CHECK(patchNode1->patch().explicitSubdivisions() == std::nullopt);
      linkedPatchNode = dynamic_cast<PatchNode*>(groupNode2->children().front());
      REQUIRE(linkedPatchNode != nullptr);
      CHECK(linkedPatchNode->patch().explicitSubdivisions() == std::nullopt);
    }
  }
}

} // namespace tb::mdl

/*
 Copyright (C) 2022 Kristian Duske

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

#include "gl/OrthographicCamera.h"
#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/EditorContext.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/Hit.h"
#include "mdl/LockState.h"
#include "mdl/Map.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Picking.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/TestUtils.h"
#include "mdl/WorldNode.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/PickRequest.h"
#include "ui/SelectionTool.h"

#include "kd/result.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>

namespace tb::ui
{
using namespace Catch::Matchers;

TEST_CASE("SelectionTool")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();

  SECTION("tool returns itself")
  {
    auto tool = SelectionTool{document};
    CHECK(&tool.tool() == static_cast<Tool*>(&tool));
  }

  SECTION("cancel always returns false")
  {
    auto tool = SelectionTool{document};
    CHECK(!tool.cancel());
  }

  SECTION("clicking")
  {
    const auto& worldNode = map.worldNode();
    auto builder = mdl::BrushBuilder{
      worldNode.mapFormat(),
      map.worldBounds(),
      map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
      map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

    auto tool = SelectionTool{document};

    GIVEN("A group node")
    {
      auto* brushNode =
        new mdl::BrushNode{builder.createCube(32.0, "some_face") | kdl::value()};
      auto* entityNode = new mdl::EntityNode{mdl::Entity{{{"origin", "64 0 0"}}}};
      auto* groupNode = new mdl::GroupNode(mdl::Group{"some_group"});

      addNodes(map, {{&parentForNodes(map), {groupNode}}});
      addNodes(map, {{groupNode, {brushNode, entityNode}}});

      auto camera = gl::OrthographicCamera{};

      AND_GIVEN("A pick ray that points at the top face of the brush")
      {
        camera.moveTo({0, 0, 32});
        camera.setDirection({0, 0, -1}, {0, 1, 0});

        const auto pickRay = vm::ray3d{camera.pickRay({0, 0, 0})};

        auto pickResult = mdl::PickResult{};
        pick(map, pickRay, pickResult);
        REQUIRE(pickResult.all().size() == 1);

        REQUIRE(map.selection().brushFaces.empty());

        auto inputState = InputState{0.0f, 0.0f};
        inputState.setPickRequest({pickRay, camera});
        inputState.setPickResult(std::move(pickResult));

        WHEN("I click once")
        {
          inputState.mouseDown(MouseButtons::Left);
          tool.mouseClick(inputState);
          inputState.mouseUp(MouseButtons::Left);

          THEN("The group gets selected")
          {
            CHECK(map.selection().brushFaces.empty());
            CHECK(map.selection() == mdl::makeSelection(map, {groupNode}));
          }
        }

        WHEN("I double click")
        {
          inputState.mouseDown(MouseButtons::Left);
          tool.mouseDoubleClick(inputState);
          inputState.mouseUp(MouseButtons::Left);

          THEN("The group is opened")
          {
            CHECK(map.selection().brushFaces.empty());
            CHECK(!map.selection().hasNodes());
            CHECK(map.editorContext().currentGroup() == groupNode);
          }
        }
      }
    }

    GIVEN("A brush node and an entity node")
    {
      auto brush = builder.createCube(
                     32.0,
                     "left_face",
                     "right_face",
                     "front_face",
                     "back_face",
                     "top_face",
                     "bottom_face")
                   | kdl::value();
      auto* brushNode = new mdl::BrushNode{std::move(brush)};

      const auto topFaceIndex = *brushNode->brush().findFace("top_face");
      const auto frontFaceIndex = *brushNode->brush().findFace("front_face");

      auto* entityNode = new mdl::EntityNode{mdl::Entity{{{"origin", "64 0 0"}}}};

      addNodes(map, {{&parentForNodes(map), {brushNode, entityNode}}});

      auto camera = gl::OrthographicCamera{};

      AND_GIVEN("A pick ray that points at the top face of the brush")
      {
        camera.moveTo({0, 0, 32});
        camera.setDirection({0, 0, -1}, {0, 1, 0});

        const auto pickRay = vm::ray3d{camera.pickRay({0, 0, 0})};

        auto pickResult = mdl::PickResult{};
        pick(map, pickRay, pickResult);
        REQUIRE(pickResult.all().size() == 1);

        REQUIRE(map.selection().brushFaces.empty());

        auto inputState = InputState{0.0f, 0.0f};
        inputState.setPickRequest({pickRay, camera});
        inputState.setPickResult(std::move(pickResult));

        WHEN("I shift click once")
        {
          inputState.setModifierKeys(ModifierKeys::Shift);
          inputState.mouseDown(MouseButtons::Left);
          tool.mouseClick(inputState);
          inputState.mouseUp(MouseButtons::Left);

          THEN("The top face get selected")
          {
            CHECK(
              map.selection().brushFaces
              == std::vector<mdl::BrushFaceHandle>{{brushNode, topFaceIndex}});
            CHECK(!map.selection().hasNodes());
          }

          AND_WHEN("I shift click on the selected face again")
          {
            inputState.setModifierKeys(ModifierKeys::Shift);
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("The top face remains selected")
            {
              CHECK(
                map.selection().brushFaces
                == std::vector<mdl::BrushFaceHandle>{{brushNode, topFaceIndex}});
              CHECK(!map.selection().hasNodes());
            }
          }

          AND_WHEN("I shift+ctrl click on the selected face again")
          {
            inputState.setModifierKeys(ModifierKeys::Shift | ModifierKeys::CtrlCmd);
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("The top face gets deselected")
            {
              CHECK(map.selection().brushFaces.empty());
              CHECK(!map.selection().hasNodes());
            }
          }
        }

        WHEN("I click once")
        {
          inputState.mouseDown(MouseButtons::Left);
          tool.mouseClick(inputState);
          inputState.mouseUp(MouseButtons::Left);

          THEN("The brush gets selected")
          {
            CHECK(map.selection().brushFaces.empty());
            CHECK(map.selection() == mdl::makeSelection(map, {brushNode}));
          }

          AND_WHEN("I click on the selected brushagain")
          {
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("The brush remains selected")
            {
              CHECK(map.selection().brushFaces.empty());
              CHECK(map.selection() == mdl::makeSelection(map, {brushNode}));
            }
          }

          AND_WHEN("I ctrl click on the selected brush again")
          {
            inputState.setModifierKeys(ModifierKeys::CtrlCmd);
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("The brush gets deselected")
            {
              CHECK(map.selection().brushFaces.empty());
              CHECK(!map.selection().hasNodes());
            }
          }
        }

        WHEN("I shift double click")
        {
          inputState.setModifierKeys(ModifierKeys::Shift);
          inputState.mouseDown(MouseButtons::Left);
          tool.mouseDoubleClick(inputState);
          inputState.mouseUp(MouseButtons::Left);

          THEN("All brush faces are selected")
          {
            CHECK(map.selection().brushFaces.size() == 6);
            CHECK(!map.selection().hasNodes());
          }
        }

        WHEN("I double click")
        {
          inputState.mouseDown(MouseButtons::Left);
          tool.mouseDoubleClick(inputState);
          inputState.mouseUp(MouseButtons::Left);

          THEN("All nodes are selected")
          {
            CHECK(map.selection().brushFaces.empty());
            CHECK(map.selection() == mdl::makeSelection(map, {brushNode, entityNode}));
          }
        }

        AND_GIVEN("The front face of the brush is selected")
        {
          selectBrushFaces(map, {{brushNode, frontFaceIndex}});

          WHEN("I shift click once")
          {
            inputState.setModifierKeys(ModifierKeys::Shift);
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("The top face get selected")
            {
              CHECK(
                map.selection().brushFaces
                == std::vector<mdl::BrushFaceHandle>{{brushNode, topFaceIndex}});
              CHECK(!map.selection().hasNodes());
            }
          }

          WHEN("I shift+ctrl click once")
          {
            inputState.setModifierKeys(ModifierKeys::Shift | ModifierKeys::CtrlCmd);
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("Both the front and the top faces are selected")
            {
              CHECK_THAT(
                map.selection().brushFaces,
                UnorderedEquals(std::vector<mdl::BrushFaceHandle>{
                  {brushNode, topFaceIndex}, {brushNode, frontFaceIndex}}));
              CHECK(!map.selection().hasNodes());
            }
          }

          WHEN("A brush node with a coplanar face exists and its front face is selected")
          {
            auto coplanarBrush =
              builder.createCube(
                32.0,
                "left_face",
                "right_face",
                "front_face",
                "back_face",
                "top_face",
                "bottom_face")
              | kdl::and_then([&](auto b) {
                  return b.transform(
                           map.worldBounds(),
                           vm::translation_matrix(vm::vec3d{32, 0, 0}),
                           false)
                         | kdl::transform([&]() { return std::move(b); });
                })
              | kdl::value();

            auto* coplanarBrushNode = new mdl::BrushNode{std::move(coplanarBrush)};
            addNodes(map, {{&parentForNodes(map), {coplanarBrushNode}}});

            const auto coplanarTopFaceIndex =
              *coplanarBrushNode->brush().findFace("top_face");
            mdl::selectBrushFaces(map, {{brushNode, frontFaceIndex}});

            AND_WHEN("I select all adjacent coplanar faces")
            {
              inputState.setModifierKeys(ModifierKeys::Shift | ModifierKeys::Alt);
              inputState.mouseDown(MouseButtons::Left);
              tool.mouseDoubleClick(inputState);
              inputState.mouseUp(MouseButtons::Left);

              THEN("The clicked face's coplanar region is selected")
              {
                CHECK_THAT(
                  map.selection().brushFaces,
                  UnorderedEquals(std::vector<mdl::BrushFaceHandle>{
                    {brushNode, topFaceIndex},
                    {coplanarBrushNode, coplanarTopFaceIndex}}));
                CHECK(!map.selection().hasNodes());
              }
            }

            AND_WHEN("I add all adjacent coplanar faces")
            {
              inputState.setModifierKeys(
                ModifierKeys::CtrlCmd | ModifierKeys::Shift | ModifierKeys::Alt);
              inputState.mouseDown(MouseButtons::Left);
              tool.mouseDoubleClick(inputState);
              inputState.mouseUp(MouseButtons::Left);

              THEN("The clicked face's coplanar region is added to the selection")
              {
                CHECK_THAT(
                  map.selection().brushFaces,
                  UnorderedEquals(std::vector<mdl::BrushFaceHandle>{
                    {brushNode, frontFaceIndex},
                    {brushNode, topFaceIndex},
                    {coplanarBrushNode, coplanarTopFaceIndex}}));
                CHECK(!map.selection().hasNodes());
              }
            }
          }

          WHEN("I click once")
          {
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("The brush gets selected")
            {
              CHECK(map.selection().brushFaces.empty());
              CHECK(map.selection() == mdl::makeSelection(map, {brushNode}));
            }
          }

          WHEN("I ctrl click once")
          {
            inputState.setModifierKeys(ModifierKeys::CtrlCmd);
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("The brush gets selected")
            {
              CHECK(map.selection().brushFaces.empty());
              CHECK(map.selection() == mdl::makeSelection(map, {brushNode}));
            }
          }
        }

        AND_GIVEN("The entity is selected")
        {
          selectNodes(map, {entityNode});

          WHEN("I shift click once")
          {
            inputState.setModifierKeys(ModifierKeys::Shift);
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("The top face get selected")
            {
              CHECK(
                map.selection().brushFaces
                == std::vector<mdl::BrushFaceHandle>{{brushNode, topFaceIndex}});
              CHECK(!map.selection().hasNodes());
            }
          }

          WHEN("I shift+ctrl click once")
          {
            inputState.setModifierKeys(ModifierKeys::Shift | ModifierKeys::CtrlCmd);
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("The top face get selected")
            {
              CHECK(
                map.selection().brushFaces
                == std::vector<mdl::BrushFaceHandle>{{brushNode, topFaceIndex}});
              CHECK(!map.selection().hasNodes());
            }
          }

          WHEN("I click once")
          {
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("The brush gets selected")
            {
              CHECK(map.selection().brushFaces.empty());
              CHECK(map.selection() == mdl::makeSelection(map, {brushNode}));
            }
          }

          WHEN("I ctrl click once")
          {
            inputState.setModifierKeys(ModifierKeys::CtrlCmd);
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("The brush and entity both get selected")
            {
              CHECK(map.selection().brushFaces.empty());
              CHECK(map.selection() == mdl::makeSelection(map, {entityNode, brushNode}));
            }
          }
        }

        AND_GIVEN("The top face is hidden")
        {

          auto hiddenTag = mdl::Tag{"hidden", {}};

          auto newBrush = brushNode->brush();
          newBrush.face(topFaceIndex).addTag(hiddenTag);
          updateNodeContents(
            map, "Set Tag", {{brushNode, mdl::NodeContents{std::move(newBrush)}}});

          REQUIRE(brushNode->brush().face(topFaceIndex).hasTag(hiddenTag));

          map.editorContext().setHiddenTags(hiddenTag.type());
          REQUIRE_FALSE(map.editorContext().visible(
            *brushNode, brushNode->brush().face(topFaceIndex)));

          WHEN("I shift click once")
          {
            inputState.setModifierKeys(ModifierKeys::Shift);
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("Nothing happens")
            {
              CHECK(map.selection().brushFaces.empty());
              CHECK(!map.selection().hasNodes());
            }
          }

          WHEN("I click once")
          {
            inputState.mouseDown(MouseButtons::Left);
            tool.mouseClick(inputState);
            inputState.mouseUp(MouseButtons::Left);

            THEN("Nothing happens")
            {
              CHECK(map.selection().brushFaces.empty());
              CHECK(!map.selection().hasNodes());
            }
          }
        }
      }
    }
  }

  SECTION("clickingThroughHidden")
  {
    const auto& worldNode = map.worldNode();
    auto builder = mdl::BrushBuilder{
      worldNode.mapFormat(),
      map.worldBounds(),
      map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
      map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

    auto tool = SelectionTool{document};

    GIVEN("A brush visible behind the hidden face of another brush")
    {
      auto visibleBrush = builder.createCube(
                            32.0,
                            "left_face",
                            "right_face",
                            "front_face",
                            "back_face",
                            "top_face",
                            "bottom_face")
                          | kdl::value();
      auto* visibleBrushNode = new mdl::BrushNode{std::move(visibleBrush)};
      const auto visibleTopFaceIndex = *visibleBrushNode->brush().findFace("top_face");

      auto hiddenBrush = builder.createCube(
                           64.0,
                           "left_face",
                           "right_face",
                           "front_face",
                           "back_face",
                           "top_face",
                           "bottom_face")
                         | kdl::value();
      auto* hiddenBrushNode = new mdl::BrushNode{std::move(hiddenBrush)};
      const auto hiddenTopFaceIndex = *hiddenBrushNode->brush().findFace("top_face");

      addNodes(map, {{&parentForNodes(map), {visibleBrushNode, hiddenBrushNode}}});

      const auto hiddenTag = mdl::Tag{"hidden", {}};
      auto taggedBrush = hiddenBrushNode->brush();
      taggedBrush.face(hiddenTopFaceIndex).addTag(hiddenTag);
      updateNodeContents(
        map, "Set Tag", {{hiddenBrushNode, mdl::NodeContents{std::move(taggedBrush)}}});

      map.editorContext().setHiddenTags(hiddenTag.type());

      REQUIRE(hiddenBrushNode->brush().face(hiddenTopFaceIndex).hasTag(hiddenTag));
      CHECK(!map.editorContext().visible(
        *hiddenBrushNode, hiddenBrushNode->brush().face(hiddenTopFaceIndex)));

      auto camera = gl::OrthographicCamera{};
      AND_GIVEN("A pick ray that points at the top face of the brushes")
      {
        camera.moveTo({0, 0, 128});
        camera.setDirection({0, 0, -1}, {0, 1, 0});

        const auto pickRay = vm::ray3d{camera.pickRay({0, 0, 0})};

        auto pickResult = mdl::PickResult{};
        pick(map, pickRay, pickResult);
        CHECK(pickResult.all().size() == 2);
        REQUIRE(map.selection().brushFaces.empty());

        auto inputState = InputState{0.0f, 0.0f};
        inputState.setPickRequest({pickRay, camera});
        inputState.setPickResult(std::move(pickResult));

        WHEN("I shift click once")
        {
          inputState.setModifierKeys(ModifierKeys::Shift);
          inputState.mouseDown(MouseButtons::Left);
          tool.mouseClick(inputState);
          inputState.mouseUp(MouseButtons::Left);

          THEN("The top face of the visible brush get selected")
          {
            CHECK(!map.selection().hasNodes());
            CHECK(
              map.selection().brushFaces
              == std::vector<mdl::BrushFaceHandle>{
                {visibleBrushNode, visibleTopFaceIndex}});
          }
        }

        WHEN("I click once")
        {
          inputState.mouseDown(MouseButtons::Left);
          tool.mouseClick(inputState);
          inputState.mouseUp(MouseButtons::Left);

          THEN("The visible brush gets selected")
          {
            CHECK(map.selection().brushFaces.empty());
            CHECK(map.selection() == mdl::makeSelection(map, {visibleBrushNode}));
          }
        }
      }
    }
  }

  SECTION("scrolling")
  {
    const auto& worldNode = map.worldNode();
    auto builder = mdl::BrushBuilder{
      worldNode.mapFormat(),
      map.worldBounds(),
      map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
      map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

    auto tool = SelectionTool{document};

    GIVEN("Two nested brushes along the pick ray")
    {
      // the larger brush's top face is higher up, so it is hit first (at the smaller
      // distance) by a ray looking straight down; the smaller brush's top face is hit
      // second
      auto* largeBrushNode =
        new mdl::BrushNode{builder.createCube(64.0, "material") | kdl::value()};
      auto* smallBrushNode =
        new mdl::BrushNode{builder.createCube(32.0, "material") | kdl::value()};
      addNodes(map, {{&parentForNodes(map), {largeBrushNode, smallBrushNode}}});
      selectNodes(map, {largeBrushNode});

      auto camera = gl::OrthographicCamera{};
      camera.moveTo({0, 0, 128});
      camera.setDirection({0, 0, -1}, {0, 1, 0});

      const auto pickRay = vm::ray3d{camera.pickRay({0, 0, 0})};

      auto pickResult = mdl::PickResult{};
      pick(map, pickRay, pickResult);
      REQUIRE(pickResult.all().size() == 2);

      auto inputState = InputState{0.0f, 0.0f};
      inputState.setPickRequest({pickRay, camera});
      inputState.setPickResult(std::move(pickResult));

      WHEN("I scroll forward with just CtrlCmd held")
      {
        inputState.setModifierKeys(ModifierKeys::CtrlCmd);
        inputState.scroll(ScrollSource::Mouse, 0.0f, 1.0f);
        tool.mouseScroll(inputState);

        THEN("The selection drills through to the next node under the ray")
        {
          CHECK(map.selection() == mdl::makeSelection(map, {smallBrushNode}));
        }
      }

      WHEN("I scroll backward with just CtrlCmd held")
      {
        deselectAll(map);
        selectNodes(map, {smallBrushNode});

        inputState.setModifierKeys(ModifierKeys::CtrlCmd);
        inputState.scroll(ScrollSource::Mouse, 0.0f, -1.0f);
        tool.mouseScroll(inputState);

        THEN("The selection drills through to the previous node under the ray")
        {
          CHECK(map.selection() == mdl::makeSelection(map, {largeBrushNode}));
        }
      }

      WHEN("I scroll with CtrlCmd+Alt held")
      {
        const auto sizeBefore = map.grid().size();

        inputState.setModifierKeys(ModifierKeys::CtrlCmd | ModifierKeys::Alt);
        inputState.scroll(ScrollSource::Mouse, 0.0f, 1.0f);
        tool.mouseScroll(inputState);

        THEN("The grid size changes instead of drilling the selection")
        {
          CHECK(map.grid().size() != sizeBefore);
          CHECK(map.selection() == mdl::makeSelection(map, {largeBrushNode}));
        }
      }

      WHEN("I scroll with no modifiers")
      {
        const auto sizeBefore = map.grid().size();

        inputState.scroll(ScrollSource::Mouse, 0.0f, 1.0f);
        tool.mouseScroll(inputState);

        THEN("Neither the grid size nor the selection changes")
        {
          CHECK(map.grid().size() == sizeBefore);
          CHECK(map.selection() == mdl::makeSelection(map, {largeBrushNode}));
        }
      }
    }
  }

  SECTION("dragging")
  {
    const auto& worldNode = map.worldNode();
    auto builder = mdl::BrushBuilder{
      worldNode.mapFormat(),
      map.worldBounds(),
      map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
      map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

    auto tool = SelectionTool{document};

    GIVEN("A brush node and an entity node")
    {
      auto brush = builder.createCube(
                     32.0,
                     "left_face",
                     "right_face",
                     "front_face",
                     "back_face",
                     "top_face",
                     "bottom_face")
                   | kdl::value();
      auto* brushNode = new mdl::BrushNode{std::move(brush)};

      const auto topFaceIndex = *brushNode->brush().findFace("top_face");
      const auto frontFaceIndex = *brushNode->brush().findFace("front_face");

      auto* entityNode = new mdl::EntityNode{mdl::Entity{{{"origin", "64 0 0"}}}};

      addNodes(map, {{&parentForNodes(map), {brushNode, entityNode}}});

      auto camera = gl::OrthographicCamera{};
      camera.moveTo({0, 0, 32});
      camera.setDirection({0, 0, -1}, {0, 1, 0});

      const auto pickRay = vm::ray3d{camera.pickRay({0, 0, 0})};

      auto pickResult = mdl::PickResult{};
      pick(map, pickRay, pickResult);
      REQUIRE(pickResult.all().size() == 1);

      auto inputState = InputState{0.0f, 0.0f};
      inputState.setPickRequest({pickRay, camera});
      inputState.setPickResult(std::move(pickResult));

      WHEN("I drag without CtrlCmd held")
      {
        inputState.mouseDown(MouseButtons::Left);

        THEN("No drag is accepted")
        {
          CHECK(tool.acceptMouseDrag(inputState) == nullptr);
        }
      }

      WHEN("I shift+ctrl drag starting on the top face")
      {
        inputState.setModifierKeys(ModifierKeys::Shift | ModifierKeys::CtrlCmd);
        inputState.mouseDown(MouseButtons::Left);

        auto tracker = tool.acceptMouseDrag(inputState);
        REQUIRE(tracker != nullptr);

        THEN("The top face is selected")
        {
          CHECK(
            map.selection().brushFaces
            == std::vector<mdl::BrushFaceHandle>{{brushNode, topFaceIndex}});
        }

        AND_WHEN("The drag moves onto the front face")
        {
          auto frontPickResult = mdl::PickResult{};
          frontPickResult.addHit(mdl::Hit{
            mdl::BrushNode::BrushHitType,
            0.0,
            vm::vec3d{0, 0, 0},
            mdl::BrushFaceHandle{brushNode, frontFaceIndex}});

          auto dragInputState = InputState{0.0f, 0.0f};
          dragInputState.setPickRequest({pickRay, camera});
          dragInputState.setPickResult(std::move(frontPickResult));
          dragInputState.setModifierKeys(ModifierKeys::Shift | ModifierKeys::CtrlCmd);
          dragInputState.mouseDown(MouseButtons::Left);

          CHECK(tracker->update(dragInputState));

          THEN("Both faces end up selected")
          {
            CHECK_THAT(
              map.selection().brushFaces,
              UnorderedEquals(std::vector<mdl::BrushFaceHandle>{
                {brushNode, topFaceIndex}, {brushNode, frontFaceIndex}}));
          }

          tracker->end(dragInputState);
        }
      }

      WHEN("I ctrl drag starting on the brush")
      {
        inputState.setModifierKeys(ModifierKeys::CtrlCmd);
        inputState.mouseDown(MouseButtons::Left);

        auto tracker = tool.acceptMouseDrag(inputState);
        REQUIRE(tracker != nullptr);

        THEN("The brush is selected")
        {
          CHECK(map.selection() == mdl::makeSelection(map, {brushNode}));
        }

        AND_WHEN("The drag moves onto the entity")
        {
          auto entityPickResult = mdl::PickResult{};
          entityPickResult.addHit(mdl::Hit{
            mdl::EntityNode::EntityHitType, 0.0, vm::vec3d{64, 0, 0}, entityNode});

          auto dragInputState = InputState{0.0f, 0.0f};
          dragInputState.setPickRequest({pickRay, camera});
          dragInputState.setPickResult(std::move(entityPickResult));
          dragInputState.setModifierKeys(ModifierKeys::CtrlCmd);
          dragInputState.mouseDown(MouseButtons::Left);

          CHECK(tracker->update(dragInputState));

          THEN("Both the brush and the entity end up selected")
          {
            CHECK(map.selection() == mdl::makeSelection(map, {brushNode, entityNode}));
          }

          tracker->cancel();
        }
      }
    }
  }

  SECTION("[M2a] patch face selection respects open-group isolation, linked-group locking, and Ctrl+Shift")
  {
    auto tool = SelectionTool{document};
    auto makeFlatPatch = [](const double ox, const double oy) {
      auto pts = std::vector<mdl::BezierPatch::Point>{};
      for (size_t r = 0; r < 3; ++r)
      {
        for (size_t c = 0; c < 3; ++c)
        {
          pts.emplace_back(
            ox + static_cast<double>(c) * 16.0,
            oy + static_cast<double>(r) * 16.0,
            0.0,
            static_cast<double>(c),
            static_cast<double>(r));
        }
      }
      return new mdl::PatchNode{mdl::BezierPatch{3, 3, std::move(pts), "material"}};
    };

    auto* insidePatch = makeFlatPatch(0.0, 0.0);
    auto* outsidePatch = makeFlatPatch(128.0, 0.0);
    auto* groupA = new mdl::GroupNode{mdl::Group{"GroupA"}};
    groupA->addChild(insidePatch);
    addNodes(map, {{&parentForNodes(map), {groupA, outsidePatch}}});

    // 1. Open groupA -> outsidePatch must NOT be face-selectable via Shift+click
    openGroup(map, *groupA);

    auto camera = gl::OrthographicCamera{};
    camera.moveTo({144, 16, 128});
    camera.setDirection({0, 0, -1}, {0, 1, 0});
    const auto outsideRay = vm::ray3d{camera.pickRay({144, 16, 0})};

    auto outPick = mdl::PickResult{};
    outPick.addHit(mdl::Hit{mdl::PatchNode::PatchHitType, 128.0, vm::vec3d{144, 16, 0}, outsidePatch});
    auto stOut = InputState{0.0f, 0.0f};
    stOut.setPickRequest({outsideRay, camera});
    stOut.setPickResult(std::move(outPick));
    stOut.setModifierKeys(ModifierKeys::Shift);
    stOut.mouseDown(MouseButtons::Left);
    tool.mouseClick(stOut);
    stOut.mouseUp(MouseButtons::Left);
    CHECK(map.selection().patchFaces.empty());
    closeGroup(map);

    // 2. Linked-group locking when selecting/deselecting patch face
    deselectAll(map);
    selectNodes(map, {groupA});
    auto* linkedGroupB = createLinkedDuplicate(map);
    REQUIRE(linkedGroupB != nullptr);
    auto* patchInA = dynamic_cast<mdl::PatchNode*>(groupA->children().front());
    REQUIRE(patchInA != nullptr);

    deselectAll(map);
    selectPatchFaces(map, {patchInA});
    CHECK(linkedGroupB->locked());

    deselectPatchFaces(map, {patchInA});
    CHECK_FALSE(linkedGroupB->locked());

    // 3. Ctrl+Shift clicking transitively selected patch inside selected group toggles cleanly
    deselectAll(map);
    selectNodes(map, {groupA});
    REQUIRE(patchInA->transitivelySelected());
    auto inPick = mdl::PickResult{};
    inPick.addHit(mdl::Hit{mdl::PatchNode::PatchHitType, 128.0, vm::vec3d{16, 16, 0}, patchInA});
    auto stIn = InputState{0.0f, 0.0f};
    stIn.setPickRequest({outsideRay, camera});
    stIn.setPickResult(std::move(inPick));
    stIn.setModifierKeys(ModifierKeys::Shift | ModifierKeys::CtrlCmd);
    stIn.mouseDown(MouseButtons::Left);
    tool.mouseClick(stIn);
    stIn.mouseUp(MouseButtons::Left);
    // Converted to face selection and toggled patchInA off
    CHECK_FALSE(map.selection().hasNodes());
    CHECK(map.selection().patchFaces.empty());
  }

  SECTION("Empty-space click is a no-op when armed tool requests NoOpKeepArmed")
  {
    auto armedPolicy = ToolInteractionPolicy{
      EmptySpaceClickPolicy::NoOpKeepArmed,
      EmptySpaceDragPolicy::ComponentLassoWhenSelected,
      true,
      false};
    auto policyTool = SelectionTool{document, [&]() { return armedPolicy; }};

    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCube(32.0, "stone") | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode}}});
    selectNodes(map, {brushNode});
    REQUIRE(map.selection().brushes == std::vector<mdl::BrushNode*>{brushNode});

    auto emptyInput = InputState{0.0f, 0.0f};
    emptyInput.mouseDown(MouseButtons::Left);
    emptyInput.setPickResult(mdl::PickResult{});
    CHECK(policyTool.mouseClick(emptyInput));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushNode});

    // Ctrl+drag over a brush starts paint-select even when creation tool sets blocksPlainViewportSelection
    armedPolicy.blocksPlainViewportSelection = true;
    map.editorContext().setBlockSelection(true);
    auto brushInput = InputState{0.0f, 0.0f};
    brushInput.setModifierKeys(ModifierKeys::CtrlCmd);
    brushInput.mouseDown(MouseButtons::Left);
    auto pr = mdl::PickResult::byDistance();
    pr.addHit(mdl::Hit{
      mdl::BrushNode::BrushHitType,
      10.0,
      brushNode->logicalBounds().center(),
      mdl::BrushFaceHandle{brushNode, 0u}});
    brushInput.setPickResult(std::move(pr));
    auto dragTracker = policyTool.acceptMouseDrag(brushInput);
    CHECK(dragTracker != nullptr);
    if (dragTracker)
    {
      dragTracker->cancel();
    }
    map.editorContext().setBlockSelection(false);
  }
}

} // namespace tb::ui

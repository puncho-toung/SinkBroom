/*
 Copyright (C) 2019 Eric Wasylishen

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

#include "gl/PerspectiveCamera.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/EditorContext.h"
#include "mdl/Grid.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_CopyPaste.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Picking.h"
#include "mdl/Map_Selection.h"
#include "mdl/PasteType.h"
#include "mdl/TestUtils.h"
#include "mdl/WorldNode.h"
#include "ui/ClipTool.h"
#include "ui/ClipToolController.h"
#include "ui/GestureTracker.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"

#include "kd/result.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

void updatePickState(InputState& inputState, const gl::Camera& camera, mdl::Map& map)
{
  mdl::PickResult pickResult = mdl::PickResult::byDistance();
  const PickRequest pickRequest(
    vm::ray3d(camera.pickRay(
      static_cast<float>(inputState.mouseX()), static_cast<float>(inputState.mouseY()))),
    camera);

  pick(map, pickRequest.pickRay(), pickResult);

  inputState.setPickRequest(pickRequest);
  inputState.setPickResult(std::move(pickResult));
}

} // namespace

TEST_CASE("ClipToolController")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();

  // https://github.com/TrenchBroom/TrenchBroom/issues/2602
  const auto data = R"(
// entity 0
{
"classname" "worldspawn"
// brush 0
{
( 20 -16 52 ) ( 20 -16 56 ) ( 20 112 56 ) d3b_door03a [ 0 1 0 -0 ] [ 0 0 -1 0.799988 ] -0 1 1
( -16 -16 52 ) ( -12 -16 48 ) ( -12 112 48 ) d3b_door03a [ 0 -1 0 0.800049 ] [ 0.707107 0 -0.707107 -0.724365 ] -0 1 1
( -16 -16 64 ) ( -16 -16 56 ) ( -16 112 56 ) d3b_door03a [ 0 -1 0 -0 ] [ 0 0 -1 0.799988 ] -0 1 1
( 384 16 72 ) ( 385.24999999999977263 16 72 ) ( 384 16 73.24999999999994316 ) d3b_door03a [ -0.8 0 0 0.200073 ] [ 0 0 -0.8 0.600006 ] -0 1 1
( -56 -16 -128 ) ( -56 -16 -126.75 ) ( -54.75000000000022737 -16 -128 ) d3b_door03a [ 1 0 0 -0 ] [ 0 0 -1 -0 ] -0 1 1
( 384 16 72 ) ( 384 17 72 ) ( 385.24999999999977263 16 72 ) d3b_door03a [ 0.8 0 0 -0.200073 ] [ 0 -1 0 -0 ] -0 1 1
}
}
            )";
  REQUIRE(paste(map, data) == mdl::PasteType::Node);

  auto tool = ClipTool{document};
  auto controller = ClipToolController3D{tool};

  CHECK(tool.activate());

  map.grid().setSize(2); // 2^2, so this sets it to grid 4

  const auto viewport = gl::Camera::Viewport{0, 0, 1920, 1080};

  // Camera at 0 -160 64 looking towards +y
  auto camera = gl::PerspectiveCamera{
    90.0f,
    1.0f,
    8000.0f,
    viewport,
    vm::vec3f{0, -160, 64},
    vm::vec3f{0, 1, 0},
    vm::vec3f{0, 0, 1}};

  // The following test places these 2 clip points
  const auto clipPoint1 = vm::vec3d{-16, -16, 52};
  const auto clipPoint2 = vm::vec3d{20, -16, 52};

  auto clipPoint1ScreenSpace = vm::vec2f{camera.project(vm::vec3f{clipPoint1})};
  auto clipPoint2ScreenSpace = vm::vec2f{camera.project(vm::vec3f{clipPoint2})};

  // Transform the points so (0, 0) is in the upper left
  clipPoint1ScreenSpace = vm::vec2f{
    clipPoint1ScreenSpace.x(),
    static_cast<float>(viewport.height) - clipPoint1ScreenSpace.y()};
  clipPoint2ScreenSpace = vm::vec2f{
    clipPoint2ScreenSpace.x(),
    static_cast<float>(viewport.height) - clipPoint2ScreenSpace.y()};

  CHECK(!tool.canClip());
  CHECK(tool.canAddPoint(clipPoint1));

  // HACK: bias the points towards the center of the screen a bit
  // There's no way around this unless the clip tool allowed the mouse to be slightly
  // outside of the brush
  auto inputState =
    InputState{clipPoint1ScreenSpace.x() + 2.0f, clipPoint1ScreenSpace.y()};
  updatePickState(inputState, camera, map);
  REQUIRE(inputState.pickResult().size() == 1u);

  inputState.mouseDown(MouseButtons::Left);
  CHECK(controller.mouseClick(inputState));
  inputState.mouseUp(MouseButtons::Left);

  CHECK(!tool.canClip());
  CHECK(tool.canAddPoint(clipPoint2));

  // HACK: bias the points towards the center of the screen a bit
  inputState.mouseMove(
    clipPoint2ScreenSpace.x() - 2.0f, clipPoint2ScreenSpace.y(), 0.0f, 0.0f);
  updatePickState(inputState, camera, map);
  REQUIRE(inputState.pickResult().size() == 1u);

  inputState.mouseDown(MouseButtons::Left);
  CHECK(controller.mouseClick(inputState));
  inputState.mouseUp(MouseButtons::Left);

  CHECK(tool.canClip());

  tool.performClip();

  // Check the clip result
  // TODO: would be better to check the clip plane but it's not public
  const auto& objects = map.worldNode().defaultLayer()->children();
  REQUIRE(objects.size() == 1u);

  auto* brush = dynamic_cast<mdl::BrushNode*>(objects.at(0));
  REQUIRE(brush != nullptr);

  CHECK(brush->logicalBounds() == vm::bbox3d{{-16, -16, 52}, {20, 16, 72}});
}

TEST_CASE("ClipToolController.PolygonCloseCoplanarAndConcaveExtrude")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  map.grid().setSize(3); // 8-unit grid

  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
  auto* wall = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone") | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {wall}}});
  mdl::selectNodes(map, {wall});

  const vm::vec3f dir = vm::normalize(vm::vec3f{0.0f, 1.0f, -0.6f});
  const vm::vec3f right = vm::normalize(vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f}));
  const vm::vec3f up = vm::cross(right, dir);
  const gl::PerspectiveCamera cam{
    90.0f,
    1.0f,
    8000.0f,
    gl::Camera::Viewport{0, 0, 1000, 1000},
    vm::vec3f{64.0f, -200.0f, 280.0f},
    dir,
    up};

  ClipTool tool{document};
  ClipToolController3D controller{tool};
  ToolController& tc = controller;
  REQUIRE(tool.activate());

  auto makeInput = [&](
                     const vm::vec3d& worldPt,
                     const MouseButtonState btn = MouseButtons::Left,
                     const ModifierKeyState mods = ModifierKeys::None) {
    const auto winPt = cam.project(vm::vec3f{worldPt});
    const float topDownY = static_cast<float>(cam.viewport().height) - winPt.y();
    const vm::ray3d ray{cam.pickRay(winPt.x(), topDownY)};
    InputState st{winPt.x(), topDownY};
    st.setPickRequest(PickRequest{ray, cam});
    if (btn != MouseButtons::None)
    {
      st.mouseDown(btn);
    }
    st.setModifierKeys(mods);
    auto pr = mdl::PickResult::byDistance();
    mdl::pick(map, ray, pr);
    tc.pick(st, pr);
    st.setPickResult(std::move(pr));
    return st;
  };

  SECTION("Clicking point #0 at 3 points closes loop into Polygon2D")
  {
    CHECK(tc.mouseClick(makeInput(vm::vec3d{16, 16, 128})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{96, 16, 128})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{16, 96, 128})));
    REQUIRE(tool.canClip());
    REQUIRE(tool.canClosePolygon());

    CHECK(tc.mouseClick(makeInput(vm::vec3d{16, 16, 128})));
    CHECK(tool.hasPolygon());
    CHECK(tool.isPolygonClosed());
    CHECK_FALSE(tool.canClip());
    CHECK(tool.pointCount() == 3u);
  }

  SECTION("4th+ points stay coplanar across gap and Shift+Drag extrudes concave L-shape")
  {
    CHECK(tc.mouseClick(makeInput(vm::vec3d{16, 16, 128})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{80, 16, 128})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{80, 48, 128})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{48, 48, 128})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{48, 80, 128})));
    // Place 6th point beyond brush edge on z=128 plane to verify coplanar ray-plane placement
    CHECK(tc.mouseClick(makeInput(vm::vec3d{-16, 80, 128})));

    REQUIRE(tool.hasPolygon());
    REQUIRE(tool.pointCount() == 6u);
    for (const auto& pt : tool.polygonPoints())
    {
      CHECK(pt.z() == Catch::Approx(128.0));
    }
    REQUIRE(tool.polygonDecomposition().has_value());
    CHECK_FALSE(tool.polygonDecomposition()->isConvex);

    // Zero-delta Shift+Drag inside L-shape arm preserves 2D polygon intact
    {
      auto shiftDown =
        makeInput(vm::vec3d{32, 32, 128}, MouseButtons::Left, ModifierKeys::Shift);
      auto tracker = tc.acceptMouseDrag(shiftDown);
      REQUIRE(tracker != nullptr);
      tracker->end(shiftDown);
      CHECK(tool.hasPolygon());
      CHECK_FALSE(tool.hasVolume());
    }

    // Shift+Drag in the concave notch outside L-shape does NOT start extrusion
    {
      auto notchShiftDown =
        makeInput(vm::vec3d{72, 72, 128}, MouseButtons::Left, ModifierKeys::Shift);
      CHECK(tc.acceptMouseDrag(notchShiftDown) == nullptr);
    }

    // Real Shift+Drag down by -48 u promotes to compound 2-brush 3D volume
    {
      auto shiftDown =
        makeInput(vm::vec3d{32, 32, 128}, MouseButtons::Left, ModifierKeys::Shift);
      auto tracker = tc.acceptMouseDrag(shiftDown);
      REQUIRE(tracker != nullptr);
      auto shiftDrag =
        makeInput(vm::vec3d{32, 32, 80}, MouseButtons::Left, ModifierKeys::Shift);
      CHECK(tracker->update(shiftDrag));
      tracker->end(shiftDrag);
      REQUIRE(tool.hasVolume());
      CHECK(tool.isCompoundVolume());
      CHECK(tool.volumeBrushes().size() == 2u);
      CHECK(tool.volumeBounds()->min.z() == Catch::Approx(80.0));
      CHECK(tool.volumeBounds()->max.z() == Catch::Approx(128.0));
    }
  }

  SECTION("Dragging point #3 in 3-pt Clip mode repositions point #3 without spawning point #4")
  {
    CHECK(tc.mouseClick(makeInput(vm::vec3d{16, 16, 128})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{96, 16, 128})));
    REQUIRE(tool.pointCount() == 2u);

    // Press-and-drag to place point #3 and reposition it
    auto dragStart = makeInput(vm::vec3d{80, 48, 128});
    auto tracker = tc.acceptMouseDrag(dragStart);
    REQUIRE(tracker != nullptr);
    CHECK(tool.pointCount() == 3u);

    auto dragMove = makeInput(vm::vec3d{96, 80, 128});
    CHECK(tracker->update(dragMove));
    tracker->end(dragMove);

    CHECK(tool.pointCount() == 3u);
    CHECK(tool.canClip());
    CHECK_FALSE(tool.hasPolygon());

    // Cancelling a new point drag restores point count cleanly without spurious Remove entry
    auto cancelStart = makeInput(vm::vec3d{32, 96, 128});
    auto cancelTracker = tc.acceptMouseDrag(cancelStart);
    REQUIRE(cancelTracker != nullptr);
    REQUIRE(tool.pointCount() == 4u);
    cancelTracker->cancel();
    CHECK(tool.pointCount() == 3u);
    CHECK(tool.canClip());
    CHECK_FALSE(tool.hasPolygon());
    CHECK_FALSE(tool.canRedo());
  }

  SECTION("3D sky click in 3-pt Clip mode is a no-op and does not transition to Polygon2D")
  {
    CHECK(tc.mouseClick(makeInput(vm::vec3d{16, 16, 128})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{96, 16, 128})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{16, 96, 128})));
    REQUIRE(tool.pointCount() == 3u);
    REQUIRE(tool.canClip());
    REQUIRE_FALSE(tool.hasPolygon());

    // Ray aimed at empty sky far from the brush
    const float skyX = 20.0f;
    const float skyY = 20.0f;
    const vm::ray3d skyRay{cam.pickRay(skyX, skyY)};
    InputState skyInput{skyX, skyY};
    skyInput.setPickRequest(PickRequest{skyRay, cam});
    skyInput.mouseDown(MouseButtons::Left);
    auto pr = mdl::PickResult::byDistance();
    mdl::pick(map, skyRay, pr);
    tc.pick(skyInput, pr);
    REQUIRE(pr.empty());
    skyInput.setPickResult(std::move(pr));

    tc.mouseClick(skyInput);
    CHECK(tool.pointCount() == 3u);
    CHECK(tool.canClip());
    CHECK_FALSE(tool.hasPolygon());
  }

  tool.deactivate();
}

TEST_CASE("ClipToolController.DoubleClickFaceClipDeferredSwapAndAutoTrimDepth")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();

  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
  auto* brushA = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone") | kdl::value()};
  // Intersects brushA along x=[96..128], z=[80..128] (penetration depth 48 below z=128)
  auto* brushB = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{96, 0, 80}, {224, 128, 160}}, "stone") | kdl::value()};
  // Separate brush with top face at z=96 (parallel depth 32 below z=128)
  auto* brushC = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{256, 0, 0}, {352, 128, 96}}, "stone") | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushA, brushB, brushC}}});
  mdl::selectNodes(map, {brushA});

  const vm::vec3f dir = vm::normalize(vm::vec3f{0.0f, 1.0f, -0.55f});
  const vm::vec3f right = vm::normalize(vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f}));
  const vm::vec3f up = vm::cross(right, dir);
  const gl::PerspectiveCamera cam{
    90.0f,
    1.0f,
    8000.0f,
    gl::Camera::Viewport{0, 0, 1200, 900},
    vm::vec3f{160.0f, -260.0f, 300.0f},
    dir,
    up};

  ClipTool tool{document};
  ClipToolController3D controller{tool};
  ToolController& tc = controller;
  REQUIRE(tool.activate());

  auto makeInput = [&](
                     const vm::vec3d& worldPt,
                     const ModifierKeyState mods = ModifierKeys::None) {
    const auto winPt = cam.project(vm::vec3f{worldPt});
    const float topDownY = static_cast<float>(cam.viewport().height) - winPt.y();
    const vm::ray3d ray{cam.pickRay(winPt.x(), topDownY)};
    InputState st{winPt.x(), topDownY};
    st.setPickRequest(PickRequest{ray, cam});
    st.mouseDown(MouseButtons::Left);
    st.setModifierKeys(mods);
    auto pr = mdl::PickResult::byDistance();
    mdl::pick(map, ray, pr);
    tc.pick(st, pr);
    st.setPickResult(std::move(pr));
    return st;
  };

  const vm::vec3d brushATop{48, 64, 128};
  const vm::vec3d brushBFront{176, 0, 120};
  const vm::vec3d brushCTop{304, 64, 96};

  SECTION("Double-clicking unselected intersecting brush B sets Face Clip while keeping A selected")
  {
    CHECK(tc.mouseClick(makeInput(brushBFront)));
    CHECK(controller.hasPendingSelectionSwap());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
    CHECK_FALSE(tool.canClip());

    CHECK(tc.mouseDoubleClick(makeInput(brushBFront)));
    CHECK_FALSE(controller.hasPendingSelectionSwap());
    CHECK(tool.canClip());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
  }

  SECTION("Slow double-click (two mouseClicks within 450 ms) sets Face Clip without swapping selection")
  {
    CHECK(tc.mouseClick(makeInput(brushBFront)));
    CHECK(controller.hasPendingSelectionSwap());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    CHECK(tc.mouseClick(makeInput(brushBFront)));
    CHECK_FALSE(controller.hasPendingSelectionSwap());
    CHECK(tool.canClip());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
  }

  SECTION("Single-clicking unselected brush B and flushing swaps selection to B")
  {
    CHECK(tc.mouseClick(makeInput(brushBFront)));
    CHECK(controller.hasPendingSelectionSwap());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    CHECK(controller.flushPendingSelectionSwap());
    CHECK_FALSE(controller.hasPendingSelectionSwap());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushB});
  }

  SECTION("Removing B before flushPendingSelectionSwap is a safe no-op")
  {
    CHECK(tc.mouseClick(makeInput(brushBFront)));
    REQUIRE(controller.hasPendingSelectionSwap());

    mdl::removeNodes(map, {brushB});
    CHECK_FALSE(controller.hasPendingSelectionSwap());
    CHECK_FALSE(controller.flushPendingSelectionSwap());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
  }

  SECTION("Auto-Trim double-click sets depth from parallel face and overlapping perpendicular side face")
  {
    CHECK(tc.mouseClick(makeInput(brushATop, ModifierKeys::Shift)));
    REQUIRE(tool.hasTrimFace());
    REQUIRE(tool.trimFullDepth());

    // Double-click parallel +Z face on C at z=96 -> depth 32 u
    CHECK(tc.mouseClick(makeInput(brushCTop)));
    CHECK(tool.hasTrimFace()); // click #1 must NOT clear trim face!
    CHECK(tc.mouseDoubleClick(makeInput(brushCTop)));
    CHECK(tool.hasTrimFace());
    CHECK_FALSE(tool.trimFullDepth());
    CHECK(tool.trimDepth() == Catch::Approx(32.0));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    // Double-click perpendicular -Y side face of intersecting brush B -> penetration depth 48 u
    CHECK(tc.mouseClick(makeInput(brushBFront)));
    CHECK(tool.hasTrimFace());
    CHECK(tc.mouseDoubleClick(makeInput(brushBFront)));
    CHECK(tool.hasTrimFace());
    CHECK_FALSE(tool.trimFullDepth());
    CHECK(tool.trimDepth() == Catch::Approx(48.0));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
  }

  SECTION("Double-clicking brush B after 3 clip points switches cleanly to FaceClip instead of 4-pt Polygon2D")
  {
    CHECK(tc.mouseClick(makeInput(vm::vec3d{16, 16, 128})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{80, 16, 128})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{16, 80, 128})));
    REQUIRE(tool.pointCount() == 3u);
    REQUIRE(tool.canClip());
    REQUIRE_FALSE(tool.hasPolygon());

    // Click #1 of double-click on B promotes to 4-pt Polygon2D; mouseDoubleClick rolls it
    // back and switches cleanly to FaceClip on B while keeping A selected!
    CHECK(tc.mouseClick(makeInput(brushBFront)));
    CHECK(tool.hasPolygon());
    CHECK(tc.mouseDoubleClick(makeInput(brushBFront)));
    CHECK_FALSE(tool.hasPolygon());
    CHECK(tool.canClip());
    CHECK_FALSE(tool.hasPoints());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
  }

  SECTION("Single-click on A1 during multi-brush FaceClip keeps both A1 and A2 selected")
  {
    mdl::selectNodes(map, {brushA, brushC});
    REQUIRE(map.selection().brushes.size() == 2u);

    CHECK(tc.mouseDoubleClick(makeInput(brushBFront)));
    REQUIRE(tool.canClip());
    REQUIRE_FALSE(tool.hasPoints());

    // Plain single-click on already-selected brushA is consumed so multi-selection stays intact
    CHECK(tc.mouseClick(makeInput(brushATop)));
    CHECK(map.selection().brushes.size() == 2u);
    CHECK(brushA->selected());
    CHECK(brushC->selected());
    CHECK(tool.canClip());
  }

  SECTION("Pending selection swap is shared on ClipTool across controllers and cancelled by Shift+Click or deactivate")
  {
    ClipToolController2D controller2D{tool};

    // Click on B in 3D pane arms pending swap on shared ClipTool
    CHECK(tc.mouseClick(makeInput(brushBFront)));
    CHECK(tool.hasPendingSelectionSwap());
    CHECK(controller.hasPendingSelectionSwap());
    CHECK(controller2D.hasPendingSelectionSwap());

    // Shift+Click Auto-Trim in 3D cancels pending swap across all panes
    CHECK(tc.mouseClick(makeInput(brushATop, ModifierKeys::Shift)));
    CHECK_FALSE(tool.hasPendingSelectionSwap());
    CHECK_FALSE(controller2D.hasPendingSelectionSwap());
    CHECK(tool.hasTrimFace());

    // Re-arm pending swap on B and verify deactivate() cancels it cleanly
    CHECK(tc.mouseClick(makeInput(brushBFront)));
    CHECK(tool.hasPendingSelectionSwap());
    CHECK(tool.deactivate());
    CHECK_FALSE(tool.hasPendingSelectionSwap());
    CHECK_FALSE(controller2D.flushPendingSelectionSwap());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    REQUIRE(tool.activate());
  }

  tool.deactivate();
}

} // namespace tb::ui

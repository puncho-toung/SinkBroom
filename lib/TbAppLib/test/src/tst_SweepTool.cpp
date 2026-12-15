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

#include "gl/Camera.h"
#include "gl/OrthographicCamera.h"
#include "gl/PerspectiveCamera.h"
#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/EdgeSweep.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/WorldNode.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/PickRequest.h"
#include "ui/SweepTool.h"
#include "ui/SweepToolController.h"

#include "kd/result.h"

#include "vm/approx.h"
#include "vm/bbox.h"
#include "vm/constants.h"
#include "vm/ray.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace tb::ui
{
namespace
{

gl::PerspectiveCamera make3DCamera()
{
  const vm::vec3f pos{-80.0f, -96.0f, 144.0f};
  const vm::vec3f dir = vm::normalize(vm::vec3f{112.0f, 128.0f, -96.0f});
  const vm::vec3f right = vm::normalize(vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f}));
  const vm::vec3f up = vm::cross(right, dir);
  return gl::PerspectiveCamera{
    90.0f, 1.0f, 8000.0f, gl::Camera::Viewport{0, 0, 800, 600}, pos, dir, up};
}

gl::OrthographicCamera makeTop2DCamera()
{
  return gl::OrthographicCamera{
    1.0f,
    8000.0f,
    gl::Camera::Viewport{0, 0, 800, 600},
    vm::vec3f{32.0f, 32.0f, 200.0f},
    vm::vec3f{0.0f, 0.0f, -1.0f},
    vm::vec3f{0.0f, 1.0f, 0.0f}};
}

gl::PerspectiveCamera makeFrontAbove3DCamera()
{
  const vm::vec3f pos{32.0f, -128.0f, 160.0f};
  const vm::vec3f dir = vm::normalize(vm::vec3f{0.0f, 160.0f, -96.0f});
  const vm::vec3f right = vm::normalize(vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f}));
  const vm::vec3f up = vm::cross(right, dir);
  return gl::PerspectiveCamera{
    90.0f, 1.0f, 8000.0f, gl::Camera::Viewport{0, 0, 800, 600}, pos, dir, up};
}

InputState makeCamInput(const gl::Camera& cam, const vm::vec3d& worldPt)
{
  const auto winPt = cam.project(vm::vec3f{worldPt});
  const float topDownY = static_cast<float>(cam.viewport().height) - winPt.y();
  const vm::ray3d ray{cam.pickRay(winPt.x(), topDownY)};
  InputState st{winPt.x(), topDownY};
  st.setPickRequest(PickRequest{ray, cam});
  return st;
}

InputState makePickedInput(
  SweepToolController& controller,
  const gl::Camera& cam,
  const vm::vec3d& worldPt,
  const MouseButtonState buttons = MouseButtons::Left,
  const ModifierKeyState mods = ModifierKeys::None)
{
  auto st = makeCamInput(cam, worldPt);
  st.mouseDown(buttons);
  st.setModifierKeys(mods);
  auto pr = mdl::PickResult::byDistance();
  controller.pick(st, pr);
  st.setPickResult(std::move(pr));
  return st;
}

mdl::PatchNode* makePatch()
{
  std::vector<mdl::BezierPatch::Point> cps;
  for (size_t r = 0u; r < 3u; ++r)
  {
    for (size_t c = 0u; c < 3u; ++c)
    {
      cps.emplace_back(
        128.0 + static_cast<double>(c) * 32.0,
        static_cast<double>(r) * 32.0,
        0.0,
        static_cast<double>(c) * 0.5,
        static_cast<double>(r) * 0.5);
    }
  }
  return new mdl::PatchNode{mdl::BezierPatch{3u, 3u, std::move(cps), "patch"}};
}

} // namespace

TEST_CASE("SweepTool.SelectionAndApplies")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* brushA = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
  auto* brushB = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{128, 0, 0}, {192, 64, 64}}, "stone") | kdl::value()};
  auto* patchNode = makePatch();
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushA, brushB, patchNode}}});

  SweepTool tool{document};
  CHECK(tool.steps() == SweepTool::DefaultSteps);
  CHECK(tool.snapToGrid());

  tool.setSteps(0);
  CHECK(tool.steps() == SweepTool::MinSteps);
  tool.setSteps(99);
  CHECK(tool.steps() == SweepTool::MaxSteps);
  tool.setSteps(SweepTool::DefaultSteps);

  SECTION("applies requires only brushes selected")
  {
    CHECK_FALSE(tool.applies());

    mdl::selectBrushFaces(map, {mdl::BrushFaceHandle{brushA, 0u}});
    CHECK_FALSE(tool.applies());

    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushA, patchNode});
    CHECK_FALSE(tool.applies());

    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushA});
    CHECK(tool.applies());
  }

  SECTION("Ctrl+click enforces a single shared face and replaces incompatible edges")
  {
    mdl::selectNodes(map, {brushA, brushB});
    REQUIRE(tool.activate());

    const vm::segment3d topSouth{{0, 0, 64}, {64, 0, 64}};
    const vm::segment3d topEast{{64, 0, 64}, {64, 64, 64}};
    const vm::segment3d topNorth{{0, 64, 64}, {64, 64, 64}};
    const vm::segment3d bottomNorth{{0, 64, 0}, {64, 64, 0}};
    const vm::segment3d brushBEdge{{128, 0, 64}, {192, 0, 64}};

    tool.selectEdge(brushA, topSouth, false);
    CHECK(tool.selectedEdgeCount() == 1u);
    CHECK_FALSE(tool.sharedFace().has_value());

    tool.selectEdge(brushA, topEast, true);
    CHECK(tool.selectedEdgeCount() == 2u);
    REQUIRE(tool.sharedFace().has_value());
    CHECK(tool.sharedFace()->brushNode == brushA);
    CHECK(
      brushA->brush().face(tool.sharedFace()->faceIndex).normal()
      == vm::approx{vm::vec3d{0, 0, 1}});

    tool.selectEdge(brushA, topNorth, true);
    CHECK(tool.selectedEdgeCount() == 3u);
    REQUIRE(tool.sharedFace().has_value());

    // Ctrl+click on an edge sharing no face with the current selection replaces it
    tool.selectEdge(brushA, bottomNorth, true);
    CHECK(tool.selectedEdgeCount() == 1u);
    CHECK(tool.isEdgeSelected(brushA, bottomNorth));
    CHECK_FALSE(tool.isEdgeSelected(brushA, topSouth));
    CHECK_FALSE(tool.sharedFace().has_value());

    // Ctrl+click on a different brush also replaces selection
    tool.selectEdge(brushB, brushBEdge, true);
    CHECK(tool.selectedEdgeCount() == 1u);
    CHECK(tool.isEdgeSelected(brushB, brushBEdge));

    // Ctrl+click on the same edge toggles it off
    tool.selectEdge(brushB, brushBEdge, true);
    CHECK_FALSE(tool.hasSelectedEdges());

    // Escape clears selection first, then returns false when nothing is selected
    tool.selectEdge(brushA, topSouth, false);
    CHECK(tool.cancel());
    CHECK_FALSE(tool.hasSelectedEdges());
    CHECK_FALSE(tool.cancel());

    tool.deactivate();
    CHECK_FALSE(tool.cancel());
  }
}

TEST_CASE("SweepTool.BendFoldDomeDragsAndCommit")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  map.grid().setSize(3); // 8-unit grid

  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
  auto* cube = new mdl::BrushNode{
    builder.createCuboid(
      vm::bbox3d{{0, 0, 0}, {64, 64, 64}},
      "side",
      "side",
      "side",
      "side",
      "swept_top",
      "bottom")
    | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {cube}}});
  mdl::selectNodes(map, {cube});

  SweepTool tool{document};
  SweepToolController controller{tool};
  REQUIRE(tool.activate());

  const auto cam = make3DCamera();

  SECTION("1-edge Bend waits 4 px to pick face, previews across+lift, wheel changes Steps, Escape cancels, release commits")
  {
    // Click starts on unselected edge -> selects it alone first
    auto press = makePickedInput(controller, cam, vm::vec3d{32, 0, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);
    CHECK(tool.dragging());
    CHECK(tool.selectedEdgeCount() == 1u);
    CHECK_FALSE(tool.hasPreview());
    CHECK(tool.dragStatusText().empty());

    // Tiny movement (< 4 px) does not lock a face or build preview yet
    auto tinyMove = press;
    tinyMove.mouseMove(press.mouseX() + 1.0f, press.mouseY() - 1.0f, 1.0f, -1.0f);
    REQUIRE(tracker->update(tinyMove));
    CHECK_FALSE(tool.hasPreview());
    CHECK_FALSE(tool.lastResult().has_value());

    // Drag across top face to opposite edge (across = 64, lift = 0)
    auto acrossMove = makeCamInput(cam, vm::vec3d{32, 64, 64});
    acrossMove.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(acrossMove));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->kind == mdl::EdgeSweepKind::Bend);
    CHECK(tool.lastResult()->angle == Catch::Approx(vm::Cd::half_pi()).margin(1e-6));
    CHECK(tool.previewBrushCount() == 1u);
    CHECK(tool.dragStatusText() == "Bend 90 deg");

    // Lift off the face by 16 u and extend 32 u past R = 80 (across = 112, lift = 16)
    auto liftAndRun = makeCamInput(cam, vm::vec3d{32, 112, 80});
    liftAndRun.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(liftAndRun));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->innerRadius == Catch::Approx(16.0));
    CHECK(tool.lastResult()->straight == Catch::Approx(32.0));
    CHECK(tool.previewBrushCount() == 5u); // 4 bend slices + 1 straight piece
    CHECK(tool.dragStatusText() == "Bend 90 deg r 16 +32");

    // 1 physical wheel notch (3 lines at 3 lines/step) increments Steps from 4 to 5
    auto wheelUp = liftAndRun;
    wheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
    tracker->mouseScroll(wheelUp);
    CHECK(tool.steps() == 5);
    CHECK(tool.previewBrushCount() == 6u); // 5 bend slices + 1 straight piece

    // Map is untouched during preview
    CHECK(map.worldNode().defaultLayer()->childCount() == 1u);

    SECTION("Escape cancels without undo entry")
    {
      const bool hadUndo = map.canUndoCommand();
      tracker->cancel();
      CHECK_FALSE(tool.dragging());
      CHECK_FALSE(tool.hasPreview());
      CHECK(map.worldNode().defaultLayer()->childCount() == 1u);
      CHECK(map.canUndoCommand() == hadUndo);
    }

    SECTION("LMB release commits in one Sweep transaction, adds new brushes to selection, and preserves material")
    {
      tracker->end(liftAndRun);
      CHECK_FALSE(tool.dragging());
      CHECK_FALSE(tool.hasPreview());
      CHECK_FALSE(tool.hasSelectedEdges());

      // Original brush + 6 new brushes
      CHECK(map.worldNode().defaultLayer()->childCount() == 7u);
      // Original brush stays selected and all 6 new brushes are added to the selection
      REQUIRE(map.selection().brushes.size() == 7u);
      CHECK(
        std::ranges::find(map.selection().brushes, cube)
        != map.selection().brushes.end());
      CHECK(cube->brush().bounds() == vm::bbox3d{{0, 0, 0}, {64, 64, 64}});

      // New brushes carry the swept top face's material
      size_t sweptCount = 0u;
      for (const auto* child : map.worldNode().defaultLayer()->children())
      {
        const auto* brushNode = dynamic_cast<const mdl::BrushNode*>(child);
        if (brushNode && brushNode != cube)
        {
          ++sweptCount;
          CHECK(brushNode->brush().face(0u).materialName() == "swept_top");
        }
      }
      CHECK(sweptCount == 6u);

      // Single undo removes all 6 added brushes and restores original selection
      REQUIRE(map.canUndoCommand());
      REQUIRE(map.undoCommandName() != nullptr);
      CHECK(*map.undoCommandName() == "Sweep");
      map.undoCommand();
      CHECK(map.worldNode().defaultLayer()->childCount() == 1u);
      REQUIRE(map.selection().brushes.size() == 1u);
      CHECK(map.selection().brushes.front() == cube);
    }
  }

  SECTION("2-edge Fold previews two brushes and wheel rolls back and forth without dead clicks")
  {
    tool.selectEdge(cube, vm::segment3d{{0, 0, 64}, {64, 0, 64}}, false);
    tool.selectEdge(cube, vm::segment3d{{0, 64, 64}, {64, 64, 64}}, true);
    REQUIRE(tool.selectedEdgeCount() == 2u);
    REQUIRE(tool.sharedFace().has_value());

    auto press = makePickedInput(controller, cam, vm::vec3d{32, 0, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);

    auto dragMid = makeCamInput(cam, vm::vec3d{32, 32, 80});
    dragMid.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(dragMid));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->kind == mdl::EdgeSweepKind::Fold);
    CHECK(tool.lastResult()->angle == Catch::Approx(vm::Cd::half_pi()).margin(1e-6));
    CHECK(tool.previewBrushCount() == 2u);
    CHECK(tool.dragStatusText() == "Fold 90 deg h +16");

    // Wheel down 1 notch rolls back by 1 slice without changing Steps setting
    auto wheelDown = dragMid;
    wheelDown.scroll(ScrollSource::Mouse, 0.0f, -3.0f, 3.0f);
    tracker->mouseScroll(wheelDown);
    CHECK(tool.steps() == 4);
    CHECK(tool.dragRollNotches() == -1);
    REQUIRE(tool.lastResult().has_value());
    CHECK(
      tool.lastResult()->angle == Catch::Approx(vm::Cd::half_pi() * 0.75).margin(1e-6));

    // Scrolling far down clamps at 0 so the very next scroll up immediately advances
    for (int i = 0; i < 10; ++i)
    {
      tracker->mouseScroll(wheelDown);
    }
    CHECK(tool.dragRollNotches() == -4);

    auto wheelUp = dragMid;
    wheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
    tracker->mouseScroll(wheelUp);
    CHECK(tool.dragRollNotches() == -3);
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->angle == Catch::Approx(vm::Cd::half_pi() * 0.25).margin(1e-6));

    tracker->end(dragMid);
    CHECK(map.worldNode().defaultLayer()->childCount() == 3u);
  }

  SECTION("4-edge Dome previews four panels and commits under source brush's parent group")
  {
    auto* groupNode = mdl::groupSelectedNodes(map, "DomeGroup");
    REQUIRE(groupNode != nullptr);
    mdl::openGroup(map, *groupNode);
    mdl::selectNodes(map, {cube});

    tool.selectEdge(cube, vm::segment3d{{0, 0, 64}, {64, 0, 64}}, false);
    tool.selectEdge(cube, vm::segment3d{{64, 0, 64}, {64, 64, 64}}, true);
    tool.selectEdge(cube, vm::segment3d{{64, 64, 64}, {0, 64, 64}}, true);
    tool.selectEdge(cube, vm::segment3d{{0, 64, 64}, {0, 0, 64}}, true);
    REQUIRE(tool.selectedEdgeCount() == 4u);

    auto press = makePickedInput(controller, cam, vm::vec3d{32, 0, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);

    auto dragCenter = makeCamInput(cam, vm::vec3d{32, 32, 64});
    dragCenter.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(dragCenter));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->kind == mdl::EdgeSweepKind::Dome);
    CHECK(tool.previewBrushCount() == 4u);
    CHECK(tool.dragStatusText() == "Dome 90 deg h 32");

    tracker->end(dragCenter);
    CHECK(groupNode->childCount() == 5u);
    CHECK(map.worldNode().defaultLayer()->childCount() == 1u);
  }
}

TEST_CASE("SweepTool.2DOrthographicPickAndDrag")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  map.grid().setSize(3); // 8-unit grid

  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
  auto* cube = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {cube}}});
  mdl::selectNodes(map, {cube});

  SweepTool tool{document};
  SweepToolController controller{tool};
  REQUIRE(tool.activate());

  const auto cam2d = makeTop2DCamera();

  // Picking an end-on vertical corner edge succeeds in Top 2D view via fallback
  auto cornerInput = makePickedInput(controller, cam2d, vm::vec3d{0, 0, 64});
  using namespace mdl::HitFilters;
  const auto& cornerHit =
    cornerInput.pickResult().first(type(SweepTool::BrushEdgeHitType));
  REQUIRE(cornerHit.isMatch());
  const auto& cornerEdge = cornerHit.target<SweepBrushEdge>();
  CHECK(vm::is_equal(cornerEdge.segment, vm::segment3d{{0, 0, 0}, {0, 0, 64}}, 0.05));

  // Dragging a horizontal top edge in Top 2D view locks the top face immediately
  // (FacePlane mode, lift = 0) and builds a quarter-turn bend.
  auto press = makePickedInput(controller, cam2d, vm::vec3d{32, 0, 64});
  auto tracker = controller.acceptMouseDrag(press);
  REQUIRE(tracker != nullptr);

  auto dragAcross = makeCamInput(cam2d, vm::vec3d{32, 64, 64});
  dragAcross.mouseDown(MouseButtons::Left);
  REQUIRE(tracker->update(dragAcross));
  REQUIRE(tool.lastResult().has_value());
  CHECK(tool.lastResult()->kind == mdl::EdgeSweepKind::Bend);
  CHECK(tool.dragAcross() == Catch::Approx(64.0));
  CHECK(tool.dragLift() == Catch::Approx(0.0));
  CHECK(tool.previewBrushCount() == 1u);

  tracker->end(dragAcross);
  CHECK(map.worldNode().defaultLayer()->childCount() == 2u);
}

TEST_CASE("SweepTool.FacePlaneAltLiftGrazingCacheAndNodeChanges")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  map.grid().setSize(3); // 8-unit grid

  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
  auto* cube = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {cube}}});
  mdl::selectNodes(map, {cube});

  SweepTool tool{document};
  SweepToolController controller{tool};
  REQUIRE(tool.activate());

  SECTION("FacePlane mode uses Alt for lift while keeping across, and keeps lift on Alt release")
  {
    const auto frontCam = makeFrontAbove3DCamera();
    auto press = makePickedInput(controller, frontCam, vm::vec3d{32, 0, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);

    // Drag across top face in FacePlane mode: across = 64, lift = 0
    auto acrossMove = makeCamInput(frontCam, vm::vec3d{32, 64, 64});
    acrossMove.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(acrossMove));
    CHECK(tool.dragAcross() == Catch::Approx(64.0));
    CHECK(tool.dragLift() == Catch::Approx(0.0));

    // Holding Alt at the current cursor position anchors without jumping
    auto altPress = acrossMove;
    altPress.setModifierKeys(ModifierKeys::Alt);
    tracker->modifierKeyChange(altPress);
    REQUIRE(tracker->update(altPress));
    CHECK(tool.dragAcross() == Catch::Approx(64.0));
    CHECK(tool.dragLift() == Catch::Approx(0.0));

    // Moving up by 16 u on the plane through grabPoint with normal a updates lift only
    auto liftMove = makeCamInput(frontCam, vm::vec3d{32, 0, 112});
    liftMove.mouseDown(MouseButtons::Left);
    liftMove.setModifierKeys(ModifierKeys::Alt);
    REQUIRE(tracker->update(liftMove));
    CHECK(tool.dragAcross() == Catch::Approx(64.0));
    CHECK(tool.dragLift() == Catch::Approx(16.0));

    // Releasing Alt keeps lift and anchors across without jumping
    auto altRelease = liftMove;
    altRelease.setModifierKeys(ModifierKeys::None);
    tracker->modifierKeyChange(altRelease);
    REQUIRE(tracker->update(altRelease));
    CHECK(tool.dragAcross() == Catch::Approx(64.0));
    CHECK(tool.dragLift() == Catch::Approx(16.0));

    // Dragging +32 u further across updates across while keeping lift = 16
    auto acrossAgain = makeCamInput(frontCam, vm::vec3d{32, 160, 64});
    acrossAgain.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(acrossAgain));
    CHECK(tool.dragAcross() == Catch::Approx(96.0));
    CHECK(tool.dragLift() == Catch::Approx(16.0));

    tracker->cancel();
  }

  SECTION("Grazing ray preserves previous values and extreme ray clamps to world bounds diagonal")
  {
    const auto cam = make3DCamera();
    auto press = makePickedInput(controller, cam, vm::vec3d{32, 0, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);

    auto acrossMove = makeCamInput(cam, vm::vec3d{32, 64, 64});
    acrossMove.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(acrossMove));
    CHECK(tool.dragAcross() == Catch::Approx(64.0));
    CHECK(tool.dragLift() == Catch::Approx(0.0));

    // Ray nearly parallel to the cross-section plane (|dot(dir, e)| = 0.05 < GrazingSin)
    auto grazingInput = acrossMove;
    const vm::ray3d grazingRay{
      vm::vec3d{22.0, -100.0, 144.0}, vm::normalize(vm::vec3d{0.05, 0.998, -0.05})};
    grazingInput.setPickRequest(PickRequest{grazingRay, cam});
    REQUIRE(tracker->update(grazingInput));
    CHECK(tool.dragAcross() == Catch::Approx(64.0));
    CHECK(tool.dragLift() == Catch::Approx(0.0));

    // Extreme non-grazing ray hitting far outside world bounds clamps to world diagonal
    const double maxDiag = vm::length(map.worldBounds().size());
    auto farInput = acrossMove;
    const vm::vec3d farTarget{32.0, 1.0e6, 1.0e6};
    const vm::vec3d farDir = vm::normalize(vm::vec3d{1.0, 1.0, 1.0});
    const vm::ray3d farRay{farTarget - farDir * 1.0e5, farDir};
    farInput.setPickRequest(PickRequest{farRay, cam});
    REQUIRE(tracker->update(farInput));
    CHECK(tool.dragAcross() > 0.0);
    CHECK(tool.dragAcross() <= maxDiag + 1e-6);
    CHECK(tool.dragLift() > 0.0);
    CHECK(tool.dragLift() <= maxDiag + 1e-6);

    tracker->cancel();
  }

  SECTION("Preview rebuilds only when snapped parameters change and pick skips during drag")
  {
    const auto cam = make3DCamera();
    auto press = makePickedInput(controller, cam, vm::vec3d{32, 0, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);

    auto move1 = makeCamInput(cam, vm::vec3d{32, 64, 64});
    move1.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(move1));
    const uint64_t buildsAfterFirst = tool.previewBuildCount();
    CHECK(buildsAfterFirst >= 1u);

    // Controller pick does not scan edges while a drag is running
    auto dragPick = mdl::PickResult::byDistance();
    controller.pick(press, dragPick);
    CHECK(dragPick.empty());

    // Small cursor moves inside the same 8-unit grid cell do not rebuild preview
    auto moveSameCell = makeCamInput(cam, vm::vec3d{32, 66, 64});
    moveSameCell.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(moveSameCell));
    CHECK(tool.previewBuildCount() == buildsAfterFirst);

    // Moving to the next grid cell triggers one rebuild
    auto moveNextCell = makeCamInput(cam, vm::vec3d{32, 72, 64});
    moveNextCell.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(moveNextCell));
    CHECK(tool.previewBuildCount() == buildsAfterFirst + 1u);

    tracker->cancel();
  }

  SECTION("Selected edges follow brush transforms, cancel active drags, and drop when topology destroys them")
  {
    const vm::segment3d topSouth{{0, 0, 64}, {64, 0, 64}};
    tool.selectEdge(cube, topSouth, false);
    REQUIRE(tool.selectedEdgeCount() == 1u);

    // Translating the brush moves the selected edge with it; undo moves it back
    REQUIRE(mdl::translateSelection(map, vm::vec3d{16.0, 0.0, 0.0}));
    REQUIRE(tool.selectedEdgeCount() == 1u);
    CHECK(tool.isEdgeSelected(cube, vm::segment3d{{16, 0, 64}, {80, 0, 64}}));

    map.undoCommand();
    REQUIRE(tool.selectedEdgeCount() == 1u);
    CHECK(tool.isEdgeSelected(cube, topSouth));

    // A node change during an active drag cancels the drag
    const auto cam = make3DCamera();
    auto press = makePickedInput(controller, cam, vm::vec3d{32, 0, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);
    REQUIRE(tool.dragging());
    REQUIRE(mdl::translateSelection(map, vm::vec3d{16.0, 0.0, 0.0}));
    CHECK_FALSE(tool.dragging());
    CHECK_FALSE(tool.hasPreview());
    map.undoCommand();
    REQUIRE(tool.isEdgeSelected(cube, topSouth));

    // Removing a vertex of the edge destroys it and drops the stale selection
    REQUIRE(mdl::removeVertices(map, "Remove Vertex", {vm::vec3d{0.0, 0.0, 64.0}}));
    CHECK_FALSE(tool.hasSelectedEdges());
  }
}

} // namespace tb::ui

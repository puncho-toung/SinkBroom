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
#include "mdl/CircleShape.h"
#include "mdl/EdgeSweep.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_NodeLocking.h"
#include "mdl/Map_NodeVisibility.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/UvAttributes.h"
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
#include "vm/scalar.h"
#include "vm/segment.h"
#include "vm/util.h"
#include "vm/vec.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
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
  CHECK(tool.arcTurnAngle() == Catch::Approx(SweepTool::DefaultArcTurnAngle));
  CHECK(tool.pitchAngle() == Catch::Approx(SweepTool::DefaultPitchAngle));
  CHECK(tool.snapToGrid());

  tool.setSteps(0);
  CHECK(tool.steps() == SweepTool::MinSteps);
  tool.setSteps(99);
  CHECK(tool.steps() == SweepTool::MaxSteps);
  tool.setSteps(SweepTool::DefaultSteps);

  // Arc turn angle clamps to [1, 180] and accepts 1-degree increments
  tool.setArcTurnAngle(0.0);
  CHECK(tool.arcTurnAngle() == Catch::Approx(SweepTool::MinArcTurnAngle));
  tool.setArcTurnAngle(250.0);
  CHECK(tool.arcTurnAngle() == Catch::Approx(SweepTool::MaxArcTurnAngle));
  tool.setArcTurnAngle(91.0);
  CHECK(tool.arcTurnAngle() == Catch::Approx(91.0));
  tool.setArcTurnAngle(SweepTool::DefaultArcTurnAngle);

  // Pitch angle clamps to [-75, +75] and accepts 1-degree increments
  tool.setPitchAngle(-120.0);
  CHECK(tool.pitchAngle() == Catch::Approx(SweepTool::MinPitchAngle));
  tool.setPitchAngle(120.0);
  CHECK(tool.pitchAngle() == Catch::Approx(SweepTool::MaxPitchAngle));
  tool.setPitchAngle(1.0);
  CHECK(tool.pitchAngle() == Catch::Approx(1.0));
  tool.setPitchAngle(-1.0);
  CHECK(tool.pitchAngle() == Catch::Approx(-1.0));
  tool.setPitchAngle(SweepTool::DefaultPitchAngle);

  SECTION("Empty-space click is a no-op while armed; cancel clears selected edges")
  {
    mdl::selectNodes(map, {brushA});
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    const auto cam = make3DCamera();
    // Click on empty space with no edges selected -> consumed as no-op (stays armed, keeps selection)
    auto emptyClick = makePickedInput(controller, cam, vm::vec3d{-500, -500, -500});
    CHECK_FALSE(tool.hasSelectedEdges());
    CHECK(controller.mouseClick(emptyClick));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    // Select an edge, then click empty space -> no-op preserves selected edge
    const vm::segment3d topSouth{{0, 0, 64}, {64, 0, 64}};
    tool.selectEdge(brushA, topSouth, false);
    REQUIRE(tool.hasSelectedEdges());
    CHECK(controller.mouseClick(emptyClick));
    CHECK(tool.hasSelectedEdges());

    // Esc / cancel() clears selected edges while keeping the brush selected
    CHECK(controller.cancel());
    CHECK_FALSE(tool.hasSelectedEdges());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    tool.deactivate();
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

    // Ctrl+click on an edge sharing no face with the current selection replaces it on brushA
    tool.selectEdge(brushA, bottomNorth, true);
    CHECK(tool.selectedEdgeCount() == 1u);
    CHECK(tool.selectedBrushCount() == 1u);
    CHECK(tool.isEdgeSelected(brushA, bottomNorth));
    CHECK_FALSE(tool.isEdgeSelected(brushA, topSouth));
    CHECK_FALSE(tool.sharedFace().has_value());

    // Ctrl+click on a different brush accumulates edges across brushes
    tool.selectEdge(brushB, brushBEdge, true);
    CHECK(tool.selectedEdgeCount() == 2u);
    CHECK(tool.selectedBrushCount() == 2u);
    CHECK(tool.isEdgeSelected(brushA, bottomNorth));
    CHECK(tool.isEdgeSelected(brushB, brushBEdge));
    CHECK_FALSE(tool.sharedFace().has_value());

    // Adding an incompatible edge on brushA replaces ONLY brushA's edges, keeping brushB intact
    tool.selectEdge(brushA, topSouth, true);
    CHECK(tool.selectedEdgeCount() == 2u);
    CHECK(tool.selectedBrushCount() == 2u);
    CHECK(tool.isEdgeSelected(brushA, topSouth));
    CHECK_FALSE(tool.isEdgeSelected(brushA, bottomNorth));
    CHECK(tool.isEdgeSelected(brushB, brushBEdge));

    // Adding a second compatible edge on brushA sets sharedFaceForBrush(brushA) while keeping global sharedFace() empty
    tool.selectEdge(brushA, topEast, true);
    CHECK(tool.selectedEdgeCount() == 3u);
    CHECK(tool.selectedBrushCount() == 2u);
    CHECK(tool.sharedFaceForBrush(brushA).has_value());
    CHECK_FALSE(tool.sharedFaceForBrush(brushB).has_value());
    CHECK_FALSE(tool.sharedFace().has_value());

    // Ctrl+click on brushB's edge toggles it off, leaving only brushA with its sharedFace restored
    tool.selectEdge(brushB, brushBEdge, true);
    CHECK(tool.selectedEdgeCount() == 2u);
    CHECK(tool.selectedBrushCount() == 1u);
    CHECK(tool.sharedFace().has_value());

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
  auto cubeBrush = builder.createCuboid(
                     vm::bbox3d{{0, 0, 0}, {64, 64, 64}},
                     "side",
                     "side",
                     "side",
                     "side",
                     "swept_top",
                     "bottom")
                   | kdl::value();
  for (auto& face : cubeBrush.faces())
  {
    auto uv = face.uvAttributes();
    if (face.materialName() == "side")
    {
      uv.scale = vm::vec2f{0.5f, 0.25f};
    }
    else if (face.materialName() == "swept_top")
    {
      uv.scale = vm::vec2f{2.0f, 0.5f};
    }
    REQUIRE(face.setUvAttributes(uv).is_success());
  }
  auto* cube = new mdl::BrushNode{std::move(cubeBrush)};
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
    CHECK_FALSE(tracker->needsPickResult());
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
    CHECK(tool.dragStatusText() == "Bend 90 deg r 64 h 64");
    CHECK(tool.dragParamsText() == "Arc: 90 deg  Pitch: 0 deg  Steps: 4  Elbow: Straight [Grid]");

    // Lift past radius by 16 u (lift = 80) and extend 32 u past far edge (across = 96)
    auto liftAndRun = makeCamInput(cam, vm::vec3d{32, 96, 144});
    liftAndRun.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(liftAndRun));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->radius == Catch::Approx(64.0));
    CHECK(tool.lastResult()->riser == Catch::Approx(16.0));
    CHECK(tool.lastResult()->innerRadius == Catch::Approx(16.0));
    CHECK(tool.lastResult()->straight == Catch::Approx(32.0));
    CHECK(tool.lastResult()->height == Catch::Approx(80.0));
    CHECK(tool.previewBrushCount() == 3u); // 1 riser + 1 bend wedge + 1 straight prism
    CHECK(tool.dragStatusText() == "Bend 90 deg r 64 h 80 +32");

    // 1 physical wheel notch (3 lines at 3 lines/step) increments Steps from 4 to 5
    auto wheelUp = liftAndRun;
    wheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
    tracker->mouseScroll(wheelUp);
    CHECK(tool.steps() == 5);
    CHECK(tool.previewBrushCount() == 3u);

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

    SECTION("LMB release commits in one Sweep transaction, adds new brushes to selection, and preserves materials and UV scales")
    {
      tracker->end(liftAndRun);
      CHECK_FALSE(tool.dragging());
      CHECK_FALSE(tool.hasPreview());
      CHECK_FALSE(tool.hasSelectedEdges());

      // Original brush + 3 new brushes
      CHECK(map.worldNode().defaultLayer()->childCount() == 4u);
      // Original brush stays selected and all 3 new brushes are added to the selection
      REQUIRE(map.selection().brushes.size() == 4u);
      CHECK(
        std::ranges::find(map.selection().brushes, cube)
        != map.selection().brushes.end());
      CHECK(cube->brush().bounds() == vm::bbox3d{{0, 0, 0}, {64, 64, 64}});

      // Coplanar/matching side faces inherit side material + UV scale; swept faces inherit
      // swept_top material + UV scale.
      size_t sweptCount = 0u;
      size_t matchedSideFaceCount = 0u;
      size_t matchedCapFaceCount = 0u;
      for (const auto* child : map.worldNode().defaultLayer()->children())
      {
        const auto* brushNode = dynamic_cast<const mdl::BrushNode*>(child);
        if (brushNode && brushNode != cube)
        {
          ++sweptCount;
          for (const auto& f : brushNode->brush().faces())
          {
            const auto n = vm::normalize(f.normal());
            const bool isSideNormal =
              std::abs(n.x()) > 0.999 || std::abs(n.y()) > 0.999;
            if (isSideNormal)
            {
              CHECK(f.materialName() == "side");
              CHECK(f.uvAttributes().scale == vm::approx{vm::vec2f{0.5f, 0.25f}});
              ++matchedSideFaceCount;
            }
            else
            {
              CHECK(f.materialName() == "swept_top");
              CHECK(f.uvAttributes().scale == vm::approx{vm::vec2f{2.0f, 0.5f}});
              ++matchedCapFaceCount;
            }
          }
        }
      }
      CHECK(sweptCount == 3u);
      CHECK(matchedSideFaceCount > 0u);
      CHECK(matchedCapFaceCount > 0u);

      // Single undo removes all 3 added brushes and restores original selection
      REQUIRE(map.canUndoCommand());
      REQUIRE(map.undoCommandName() != nullptr);
      CHECK(*map.undoCommandName() == "Sweep");
      map.undoCommand();
      CHECK(map.worldNode().defaultLayer()->childCount() == 1u);
      REQUIRE(map.selection().brushes.size() == 1u);
      CHECK(map.selection().brushes.front() == cube);
    }
  }

  SECTION("2-edge Fold previews two brushes and wheel adjusts Steps while Alt+Wheel adjusts Arc Turn Angle")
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
    CHECK(tool.dragStatusText() == "Fold 90 deg h 48");

    // Plain wheel adjusts Steps on Fold too
    auto wheelDown = dragMid;
    wheelDown.scroll(ScrollSource::Mouse, 0.0f, -3.0f, 3.0f);
    tracker->mouseScroll(wheelDown);
    CHECK(tool.steps() == 3);

    auto wheelUp = dragMid;
    wheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
    tracker->mouseScroll(wheelUp);
    CHECK(tool.steps() == 4);

    // Alt+Wheel down reduces arcTurnAngle by 15 deg to 75 deg
    auto altWheelDown = dragMid;
    altWheelDown.setModifierKeys(ModifierKeys::Alt);
    altWheelDown.scroll(ScrollSource::Mouse, 0.0f, -3.0f, 3.0f);
    tracker->mouseScroll(altWheelDown);
    CHECK(tool.arcTurnAngle() == Catch::Approx(75.0));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->angle == Catch::Approx(vm::to_radians(75.0)).margin(1e-6));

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

    // Moving up by 16 u on the plane through grabPoint with normal a starts lifting
    // immediately from the curve top R = 64 (no 64 u dead zone), yielding lift = 80 (riser 16)
    auto liftMove = makeCamInput(frontCam, vm::vec3d{32, 0, 112});
    liftMove.mouseDown(MouseButtons::Left);
    liftMove.setModifierKeys(ModifierKeys::Alt);
    REQUIRE(tracker->update(liftMove));
    CHECK(tool.dragAcross() == Catch::Approx(64.0));
    CHECK(tool.dragLift() == Catch::Approx(80.0));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->riser == Catch::Approx(16.0));

    // Releasing Alt keeps lift and anchors across without jumping
    auto altRelease = liftMove;
    altRelease.setModifierKeys(ModifierKeys::None);
    tracker->modifierKeyChange(altRelease);
    REQUIRE(tracker->update(altRelease));
    CHECK(tool.dragAcross() == Catch::Approx(64.0));
    CHECK(tool.dragLift() == Catch::Approx(80.0));

    // Dragging +32 u further across updates across while keeping lift = 80
    auto acrossAgain = makeCamInput(frontCam, vm::vec3d{32, 160, 64});
    acrossAgain.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(acrossAgain));
    CHECK(tool.dragAcross() == Catch::Approx(96.0));
    CHECK(tool.dragLift() == Catch::Approx(80.0));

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

    // Ray nearly parallel to the cross-section plane (|dot(dir, e)| = 0.02 < 0.05)
    auto grazingInput = acrossMove;
    const vm::ray3d grazingRay{
      vm::vec3d{22.0, -100.0, 144.0}, vm::normalize(vm::vec3d{0.02, 0.998, -0.05})};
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

  SECTION("MeasureMode::VerticalPlane sweeps cleanly when looking nearly edge-on along a")
  {
    // Select two opposite edges of the top face so the top face locks immediately, then
    // view nearly edge-on along +Y (|dot(d, e)| == 0 < GrazingSin, |dot(d, n)| < 0.1).
    tool.selectEdge(cube, vm::segment3d{{0, 0, 64}, {64, 0, 64}}, false);
    tool.selectEdge(cube, vm::segment3d{{0, 64, 64}, {64, 64, 64}}, true);
    REQUIRE(tool.sharedFace().has_value());

    const vm::vec3f pos{32.0f, -200.0f, 67.0f};
    const vm::vec3f dir = vm::normalize(vm::vec3f{0.0f, 200.0f, -3.0f});
    const vm::vec3f right = vm::normalize(vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f}));
    const vm::vec3f up = vm::cross(right, dir);
    const gl::PerspectiveCamera edgeOnCam{
      90.0f, 1.0f, 8000.0f, gl::Camera::Viewport{0, 0, 800, 600}, pos, dir, up};

    auto press = makePickedInput(controller, edgeOnCam, vm::vec3d{32, 0, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);
    CHECK_FALSE(tracker->needsPickResult());

    auto dragUp = makeCamInput(edgeOnCam, vm::vec3d{32, 0, 128});
    dragUp.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(dragUp));
    CHECK(tool.dragLift() == Catch::Approx(64.0));
    CHECK(tool.dragAcross() == Catch::Approx(32.0));
    REQUIRE(tool.hasPreview());
    CHECK(tool.previewBrushCount() == 2u);

    tracker->cancel();
  }

  SECTION("Material reload clears and rebuilds preview safely; grid change updates preview; locking cancels drag")
  {
    const auto cam = make3DCamera();
    auto press = makePickedInput(controller, cam, vm::vec3d{32, 0, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);

    auto move1 = makeCamInput(cam, vm::vec3d{32, 64, 64});
    move1.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(move1));
    REQUIRE(tool.hasPreview());
    const uint64_t buildsBeforeReload = tool.previewBuildCount();

    // Material reload clears preview before pointers dangle, then rebuilds when complete
    document.materialCollectionsWillChangeNotifier();
    CHECK_FALSE(tool.hasPreview());
    document.materialCollectionsDidChangeNotifier();
    CHECK(tool.hasPreview());
    CHECK(tool.previewBuildCount() == buildsBeforeReload + 1u);

    // Grid size change while dragging rebuilds snapped preview immediately
    const uint64_t buildsBeforeGrid = tool.previewBuildCount();
    map.grid().setSize(4); // 16-unit grid
    CHECK(tool.previewBuildCount() == buildsBeforeGrid + 1u);

    // Locking the source brush cancels active drag and prunes selection
    mdl::lockNodes(map, {cube});
    CHECK_FALSE(tool.dragging());
    CHECK_FALSE(tool.hasPreview());
    CHECK_FALSE(tool.hasSelectedEdges());
    mdl::unlockNodes(map, {cube});

    // Hiding the source brush also prunes selected edges
    mdl::selectNodes(map, {cube});
    tool.selectEdge(cube, vm::segment3d{{0, 0, 64}, {64, 0, 64}}, false);
    REQUIRE(tool.hasSelectedEdges());
    mdl::hideNodes(map, {cube});
    CHECK_FALSE(tool.hasSelectedEdges());
  }
}

TEST_CASE("SweepTool.OctagonPlainWheelAndCubeAltWheel")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  map.grid().setSize(3); // 8-unit grid

  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  SECTION("1 edge of an octagon cap: plain wheel adjusts Steps and Alt+Wheel adjusts Arc Turn Angle")
  {
    auto* octagon = new mdl::BrushNode{
      builder.createCylinder(
        vm::bbox3d{{0, 0, 0}, {64, 64, 64}},
        mdl::EdgeAlignedCircle{8u},
        vm::axis::z,
        "stone")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {octagon}}});
    mdl::selectNodes(map, {octagon});

    SweepTool tool{document};
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    const auto cam = make3DCamera();

    // South top edge of the edge-aligned 8-sided cylinder sits on y = 0, z = 64
    auto press = makePickedInput(controller, cam, vm::vec3d{32, 0, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);
    CHECK(tool.selectedEdgeCount() == 1u);

    // Drag across the 8-edged top cap to its center -> single Dome panel
    auto dragCenter = makeCamInput(cam, vm::vec3d{32, 32, 64});
    dragCenter.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(dragCenter));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->kind == mdl::EdgeSweepKind::Dome);
    CHECK(tool.previewBrushCount() == 1u);
    CHECK(tool.lastResult()->angle == Catch::Approx(vm::Cd::half_pi()).margin(1e-6));
    CHECK(tool.steps() == 4);

    // Plain wheel changes Steps across all Sweep kinds including Dome
    auto wheelDown = dragCenter;
    wheelDown.scroll(ScrollSource::Mouse, 0.0f, -3.0f, 3.0f);
    tracker->mouseScroll(wheelDown);
    CHECK(tool.steps() == 3);

    auto wheelUp = dragCenter;
    wheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
    tracker->mouseScroll(wheelUp);
    CHECK(tool.steps() == 4);

    // Alt+Wheel above 90 deg on Dome skips redundant preview rebuilds
    const auto buildsAt90 = tool.previewBuildCount();
    auto altWheelUp = dragCenter;
    altWheelUp.setModifierKeys(ModifierKeys::Alt);
    altWheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
    tracker->mouseScroll(altWheelUp);
    CHECK(tool.arcTurnAngle() == Catch::Approx(105.0));
    CHECK(tool.previewBuildCount() == buildsAt90);
    tracker->mouseScroll(altWheelUp);
    CHECK(tool.arcTurnAngle() == Catch::Approx(120.0));
    CHECK(tool.previewBuildCount() == buildsAt90);

    // Alt+Wheel back down below 90 deg rebuilds Dome at 75 deg
    auto altWheelDown = dragCenter;
    altWheelDown.setModifierKeys(ModifierKeys::Alt);
    altWheelDown.scroll(ScrollSource::Mouse, 0.0f, -3.0f, 3.0f);
    tracker->mouseScroll(altWheelDown);
    tracker->mouseScroll(altWheelDown);
    tracker->mouseScroll(altWheelDown);
    CHECK(tool.steps() == 4);
    CHECK(tool.arcTurnAngle() == Catch::Approx(75.0));
    CHECK(tool.previewBuildCount() > buildsAt90);
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->angle == Catch::Approx(vm::to_radians(75.0)).margin(1e-6));

    tracker->cancel();
  }

  SECTION("1 edge of a cube face: Alt+Wheel steps Arc Turn Angle by 15 deg, Shift+Wheel steps Pitch Angle by 15 deg, and resists tremor")
  {
    auto* cube = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {cube}}});
    mdl::selectNodes(map, {cube});

    SweepTool tool{document};
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    const auto frontCam = makeFrontAbove3DCamera();
    auto press = makePickedInput(controller, frontCam, vm::vec3d{32, 0, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);

    // Drag halfway across top face in FacePlane mode: across = 32 -> 90 deg curve of radius 32
    auto halfMove = makeCamInput(frontCam, vm::vec3d{32, 32, 64});
    halfMove.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(halfMove));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->kind == mdl::EdgeSweepKind::Bend);
    CHECK(tool.steps() == 4);
    CHECK(tool.arcTurnAngle() == Catch::Approx(90.0));
    CHECK(tool.pitchAngle() == Catch::Approx(0.0));
    CHECK(tool.dragAcross() == Catch::Approx(32.0));
    CHECK(tool.dragLift() == Catch::Approx(0.0));
    CHECK(tool.lastResult()->angle == Catch::Approx(vm::Cd::half_pi()).margin(1e-6));

    // Hold Alt without moving cursor: lift stays 0 (no jump)
    auto altStill = halfMove;
    altStill.setModifierKeys(ModifierKeys::Alt);
    tracker->modifierKeyChange(altStill);
    REQUIRE(tracker->update(altStill));
    CHECK(tool.dragAcross() == Catch::Approx(32.0));
    CHECK(tool.dragLift() == Catch::Approx(0.0));

    // Alt+wheel down 1 notch reduces Arc Turn Angle by 15 deg to 75 deg and leaves Steps/lift unchanged
    auto altWheelDown = altStill;
    altWheelDown.scroll(ScrollSource::Mouse, 0.0f, -3.0f, 3.0f);
    tracker->mouseScroll(altWheelDown);
    CHECK(tool.steps() == 4);
    CHECK(tool.arcTurnAngle() == Catch::Approx(75.0));
    CHECK(tool.dragLift() == Catch::Approx(0.0));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->angle == Catch::Approx(vm::to_radians(75.0)).margin(1e-6));

    // A tiny 1.5-px tremor while Alt is held after Alt+wheel must not trigger Alt-Lift
    auto altTremor = altStill;
    altTremor.mouseMove(altStill.mouseX(), altStill.mouseY() - 1.5f, 0.0f, -1.5f);
    REQUIRE(tracker->update(altTremor));
    CHECK(tool.dragLift() == Catch::Approx(0.0));

    // Alt+wheel down via scrollX (as Qt maps Alt+wheel) steps to 60 deg
    auto altWheelDownX = altStill;
    altWheelDownX.scroll(ScrollSource::Mouse, -3.0f, 0.0f, 3.0f);
    tracker->mouseScroll(altWheelDownX);
    CHECK(tool.steps() == 4);
    CHECK(tool.arcTurnAngle() == Catch::Approx(60.0));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->angle == Catch::Approx(vm::to_radians(60.0)).margin(1e-6));

    // Alt+wheel up past 90 deg advances to 135 deg (5 notches of +15 deg from 60 deg)
    auto altWheelUp = altStill;
    altWheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
    for (int i = 0; i < 5; ++i)
    {
      tracker->mouseScroll(altWheelUp);
    }
    CHECK(tool.arcTurnAngle() == Catch::Approx(135.0));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->angle == Catch::Approx(vm::to_radians(135.0)).margin(1e-6));
    CHECK(tool.previewBrushCount() > 1u);

    // Releasing Alt without moving cursor keeps across, lift, and arcTurnAngle
    auto altRelease = halfMove;
    altRelease.setModifierKeys(ModifierKeys::None);
    tracker->modifierKeyChange(altRelease);
    REQUIRE(tracker->update(altRelease));
    CHECK(tool.dragAcross() == Catch::Approx(32.0));
    CHECK(tool.dragLift() == Catch::Approx(0.0));
    CHECK(tool.arcTurnAngle() == Catch::Approx(135.0));

    // Shift+wheel adjusts Pitch Angle by +-15 deg (both scrollY and scrollX fallback)
    auto shiftWheelUp = halfMove;
    shiftWheelUp.setModifierKeys(ModifierKeys::Shift);
    shiftWheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
    tracker->mouseScroll(shiftWheelUp);
    CHECK(tool.pitchAngle() == Catch::Approx(15.0));
    CHECK(tool.steps() == 4);
    CHECK(tool.arcTurnAngle() == Catch::Approx(135.0));

    auto shiftWheelUpX = halfMove;
    shiftWheelUpX.setModifierKeys(ModifierKeys::Shift);
    shiftWheelUpX.scroll(ScrollSource::Mouse, 3.0f, 0.0f, 3.0f);
    tracker->mouseScroll(shiftWheelUpX);
    CHECK(tool.pitchAngle() == Catch::Approx(30.0));
    CHECK(tool.dragStatusText().find("Arc:") == std::string::npos);
    CHECK(tool.dragStatusText().find("\xC2\xB0") == std::string::npos);
    CHECK(tool.dragParamsText().find("Arc: 135 deg  Pitch: 30 deg") != std::string::npos);
    CHECK(tool.dragParamsText().find("\xC2\xB0") == std::string::npos);

    auto shiftWheelDown = halfMove;
    shiftWheelDown.setModifierKeys(ModifierKeys::Shift);
    shiftWheelDown.scroll(ScrollSource::Mouse, 0.0f, -3.0f, 3.0f);
    for (int i = 0; i < 8; ++i)
    {
      tracker->mouseScroll(shiftWheelDown);
    }
    CHECK(tool.pitchAngle() == Catch::Approx(-75.0));

    // Plain wheel changes Steps and preserves Arc Turn Angle and Pitch Angle
    auto plainWheelUp = altRelease;
    plainWheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
    tracker->mouseScroll(plainWheelUp);
    CHECK(tool.steps() == 5);
    CHECK(tool.arcTurnAngle() == Catch::Approx(135.0));
    CHECK(tool.pitchAngle() == Catch::Approx(-75.0));

    tracker->cancel();
  }

  SECTION("1 edge of a cube face: Alt+Wheel clamps cleanly at 180 deg and 1 deg")
  {
    auto* cube = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {cube}}});
    mdl::selectNodes(map, {cube});

    SweepTool tool{document};
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    const auto frontCam = makeFrontAbove3DCamera();
    auto press = makePickedInput(controller, frontCam, vm::vec3d{32, 0, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);

    auto halfMove = makeCamInput(frontCam, vm::vec3d{32, 32, 64});
    halfMove.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(halfMove));

    auto altStill = halfMove;
    altStill.setModifierKeys(ModifierKeys::Alt);
    tracker->modifierKeyChange(altStill);
    REQUIRE(tracker->update(altStill));

    // 10 notches up clamps at 180 deg
    auto altWheelUp = altStill;
    altWheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
    for (int i = 0; i < 10; ++i)
    {
      tracker->mouseScroll(altWheelUp);
    }
    CHECK(tool.arcTurnAngle() == Catch::Approx(180.0));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->angle == Catch::Approx(vm::Cd::pi()).margin(1e-6));

    // 1 notch down from 180 deg gives 165 deg
    auto altWheelDown = altStill;
    altWheelDown.scroll(ScrollSource::Mouse, 0.0f, -3.0f, 3.0f);
    tracker->mouseScroll(altWheelDown);
    CHECK(tool.arcTurnAngle() == Catch::Approx(165.0));
    REQUIRE(tool.lastResult().has_value());
    CHECK(tool.lastResult()->angle == Catch::Approx(vm::to_radians(165.0)).margin(1e-6));

    // Scrolling far down clamps cleanly at 1 deg
    for (int i = 0; i < 20; ++i)
    {
      tracker->mouseScroll(altWheelDown);
    }
    CHECK(tool.arcTurnAngle() == Catch::Approx(1.0));

    // Scrolling back up from 1 deg snaps cleanly onto the 15 deg lattice (15, 30, ..., 90)
    tracker->mouseScroll(altWheelUp);
    CHECK(tool.arcTurnAngle() == Catch::Approx(15.0));
    tracker->mouseScroll(altWheelUp);
    CHECK(tool.arcTurnAngle() == Catch::Approx(30.0));
    for (int i = 0; i < 4; ++i)
    {
      tracker->mouseScroll(altWheelUp);
    }
    CHECK(tool.arcTurnAngle() == Catch::Approx(90.0));

    tracker->cancel();
  }
}

TEST_CASE("SweepTool.SpatialPickEdgeLargeSelection")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  std::vector<mdl::Node*> brushNodes;
  brushNodes.reserve(80u);
  std::vector<mdl::Node*> selectedBrushes;
  selectedBrushes.reserve(79u);
  mdl::BrushNode* targetBrush = nullptr;
  for (size_t row = 0u; row < 10u; ++row)
  {
    for (size_t col = 0u; col < 8u; ++col)
    {
      const double x = static_cast<double>(col) * 128.0;
      const double y = static_cast<double>(row) * 128.0;
      auto* b = new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{x, y, 0.0}, {x + 64.0, y + 64.0, 64.0}}, "stone")
        | kdl::value()};
      brushNodes.push_back(b);
      if (row != 0u || col != 0u)
      {
        selectedBrushes.push_back(b);
      }
      if (row == 4u && col == 3u)
      {
        targetBrush = b;
      }
    }
  }
  REQUIRE(targetBrush != nullptr);
  REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), brushNodes}}).empty());
  mdl::selectNodes(map, selectedBrushes);

  SweepTool tool{document};
  REQUIRE(tool.activate());

  const vm::vec3d targetEdgeMid{3.0 * 128.0 + 32.0, 4.0 * 128.0, 64.0};
  const gl::Camera::Viewport vp{0, 0, 800, 600};

  // 3D perspective pick hits the target selected brush edge
  {
    const vm::vec3f dir = vm::normalize(vm::vec3f{0.0f, 128.0f, -128.0f});
    const vm::vec3f right = vm::normalize(vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f}));
    const vm::vec3f up = vm::cross(right, dir);
    const gl::PerspectiveCamera cam3D{
      90.0f, 1.0f, 8000.0f, vp, vm::vec3f{416.0f, 384.0f, 192.0f}, dir, up};
    const auto winPt = cam3D.project(vm::vec3f{targetEdgeMid});
    const vm::ray3d ray{
      cam3D.pickRay(winPt.x(), static_cast<float>(vp.height) - winPt.y())};

    const auto hit = tool.pickEdge(ray, cam3D, 8.0);
    REQUIRE(hit.has_value());
    REQUIRE(hit->hasType(SweepTool::BrushEdgeHitType));
    CHECK(hit->target<SweepBrushEdge>().brushNode == targetBrush);
  }

  // 2D orthographic pick hits target selected brush and ignores unselected brush 0
  {
    const gl::OrthographicCamera cam2D{
      1.0f,
      8000.0f,
      vp,
      vm::vec3f{416.0f, 512.0f, 512.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};
    const auto winPt = cam2D.project(vm::vec3f{targetEdgeMid});
    const vm::ray3d ray{
      cam2D.pickRay(winPt.x(), static_cast<float>(vp.height) - winPt.y())};

    const auto hit = tool.pickEdge(ray, cam2D, 8.0);
    REQUIRE(hit.has_value());
    REQUIRE(hit->hasType(SweepTool::BrushEdgeHitType));
    CHECK(hit->target<SweepBrushEdge>().brushNode == targetBrush);

    const gl::OrthographicCamera cam2DUnselected{
      1.0f,
      8000.0f,
      vp,
      vm::vec3f{32.0f, 0.0f, 512.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};
    const auto unselWin = cam2DUnselected.project(vm::vec3f{32.0f, 0.0f, 64.0f});
    const vm::ray3d unselRay{
      cam2DUnselected.pickRay(unselWin.x(), static_cast<float>(vp.height) - unselWin.y())};
    CHECK_FALSE(tool.pickEdge(unselRay, cam2DUnselected, 8.0).has_value());
  }

  tool.deactivate();
}

TEST_CASE("SweepTool.MultiBrushSweeps")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  map.grid().setSize(3); // 8-unit grid
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  const auto makeFront3DCam = []() {
    const vm::vec3f pos{0.0f, -220.0f, 110.0f};
    const vm::vec3f dir = vm::normalize(vm::vec3f{0.0f, 220.0f, -70.0f});
    const vm::vec3f right = vm::normalize(vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f}));
    const vm::vec3f up = vm::cross(right, dir);
    return gl::PerspectiveCamera{
      90.0f, 1.0f, 8000.0f, gl::Camera::Viewport{0, 0, 800, 600}, pos, dir, up};
  };

  const auto makeOverhead3DCam = []() {
    const vm::vec3f pos{0.0f, -180.0f, 360.0f};
    const vm::vec3f dir = vm::normalize(vm::vec3f{0.0f, 180.0f, -296.0f});
    const vm::vec3f right = vm::normalize(vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f}));
    const vm::vec3f up = vm::cross(right, dir);
    return gl::PerspectiveCamera{
      90.0f, 1.0f, 8000.0f, gl::Camera::Viewport{0, 0, 800, 600}, pos, dir, up};
  };

  const auto makeCenteredTop2DCam = []() {
    return gl::OrthographicCamera{
      1.0f,
      8000.0f,
      gl::Camera::Viewport{0, 0, 800, 600},
      vm::vec3f{0.0f, 0.0f, 400.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};
  };

  SECTION("Single-brush regression guard when multiple brushes are selected in map")
  {
    auto* left = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-96, 0, 0}, {-32, 64, 64}}, "stone") | kdl::value()};
    auto* right = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{32, 0, 0}, {96, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {left, right}}});
    mdl::selectNodes(map, {left, right});

    SweepTool tool{document};
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    const auto cam = makeFront3DCam();
    const vm::segment3d leftInner{{-32, 0, 64}, {-32, 64, 64}};
    tool.selectEdge(left, leftInner, false);
    CHECK(tool.selectedBrushCount() == 1u);

    auto press = makePickedInput(controller, cam, vm::vec3d{-32, 32, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);
    CHECK(tool.dragging());
    CHECK_FALSE(tool.multiDragging());

    auto move = makeCamInput(cam, vm::vec3d{-32, 32, 16});
    move.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(move));
    CHECK(tool.previewBrushCount() == 1u);
    CHECK(tool.dragStatusText().find("brushes") == std::string::npos);

    tracker->cancel();
    tool.deactivate();
  }

  SECTION("Case #1 (Mirrored inner walls) and Case #2 (Heterogenous straight + bend, both grab orders)")
  {
    auto* left = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-96, 0, 0}, {-32, 64, 64}}, "stone") | kdl::value()};
    auto* right = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{32, 0, 0}, {96, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {left, right}}});
    mdl::selectNodes(map, {left, right});

    SweepTool tool{document};
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    const auto cam = makeFront3DCam();
    const vm::segment3d leftInner{{-32, 0, 64}, {-32, 64, 64}};
    const vm::segment3d rightInner{{32, 0, 64}, {32, 64, 64}};

    // Case #1: Drag down + toward center -> Mirrored with symmetric lift
    tool.selectEdge(left, leftInner, false);
    tool.selectEdge(right, rightInner, true);
    REQUIRE(tool.selectedBrushCount() == 2u);

    {
      auto press = makePickedInput(controller, cam, vm::vec3d{-32, 32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);
      CHECK(tool.multiDragging());

      // Drag down 48 and toward center +16 -> both inner walls get across=48, lift=16
      auto move = makeCamInput(cam, vm::vec3d{-16, 32, 16});
      move.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(move));
      REQUIRE(tool.dragGroupMode().has_value());
      CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Mirrored);
      REQUIRE(tool.dragTargets().size() == 2u);
      CHECK(tool.dragTargets()[0].across == Catch::Approx(48.0));
      CHECK(tool.dragTargets()[1].across == Catch::Approx(48.0));
      CHECK(tool.dragTargets()[0].lift == Catch::Approx(16.0));
      CHECK(tool.dragTargets()[1].lift == Catch::Approx(16.0));
      CHECK(tool.previewBrushCount() == 2u);
      CHECK(tool.dragStatusText().find("2 brushes Mirrored") != std::string::npos);

      // Caching: identical move does not rebuild preview
      const uint64_t buildsBefore = tool.previewBuildCount();
      REQUIRE(tracker->update(move));
      CHECK(tool.previewBuildCount() == buildsBefore);

      // Live wheel updates: Steps, Alt+Wheel ArcTurn, Shift+Wheel Pitch
      auto wheelUp = move;
      wheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
      tracker->mouseScroll(wheelUp);
      CHECK(tool.steps() == 5);
      CHECK(tool.previewBuildCount() == buildsBefore + 1u);

      auto altWheelUp = move;
      altWheelUp.setModifierKeys(ModifierKeys::Alt);
      altWheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
      tracker->mouseScroll(altWheelUp);
      CHECK(tool.arcTurnAngle() == Catch::Approx(105.0));
      CHECK(tool.previewBuildCount() == buildsBefore + 2u);

      auto shiftWheelUp = move;
      shiftWheelUp.setModifierKeys(ModifierKeys::Shift);
      shiftWheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
      tracker->mouseScroll(shiftWheelUp);
      CHECK(tool.pitchAngle() == Catch::Approx(15.0));
      CHECK(tool.previewBuildCount() == buildsBefore + 3u);

      tracker->cancel();
      tool.setSteps(SweepTool::DefaultSteps);
      tool.setArcTurnAngle(SweepTool::DefaultArcTurnAngle);
      tool.setPitchAngle(SweepTool::DefaultPitchAngle);
    }

    // Case #2a: Grab bending (right) brush and drag RIGHT -> Heterogenous (right bends, left straight)
    {
      auto press = makePickedInput(controller, cam, vm::vec3d{32, 32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);

      // Drag right +32 -> right bends across 32, left straight-extrudes 32 with strip width 32
      auto moveRight = makeCamInput(cam, vm::vec3d{64, 32, 64});
      moveRight.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveRight));
      REQUIRE(tool.dragGroupMode().has_value());
      CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Heterogenous);
      REQUIRE(tool.dragTargets().size() == 2u);
      CHECK_FALSE(tool.dragTargets()[0].straightOnly);
      CHECK(tool.dragTargets()[1].straightOnly);
      CHECK(tool.dragTargets()[0].across == Catch::Approx(32.0));
      CHECK(tool.dragTargets()[1].lift == Catch::Approx(32.0));
      CHECK(tool.dragTargets()[1].across == Catch::Approx(32.0));
      CHECK(tool.previewBrushCount() == 2u);
      CHECK(tool.dragStatusText().find("2 brushes Heterogenous") != std::string::npos);
      CHECK(tool.dragStatusText().find("1 Bend") != std::string::npos);
      CHECK(tool.dragStatusText().find("1 Extrude") != std::string::npos);

      // Dragging right +32 and down -16 expands left straight strip width to 48
      auto moveExpand = makeCamInput(cam, vm::vec3d{64, 32, 48});
      moveExpand.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveExpand));
      CHECK(tool.dragTargets()[1].across == Catch::Approx(48.0));
      CHECK(tool.dragTargets()[1].lift == Catch::Approx(32.0));

      tracker->cancel();
    }

    // Case #2b: Reverse grab — grab straight-extruding (left) brush directly and drag RIGHT
    {
      auto press = makePickedInput(controller, cam, vm::vec3d{-32, 32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);

      auto moveRight = makeCamInput(cam, vm::vec3d{0, 32, 64});
      moveRight.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveRight));
      REQUIRE(tool.dragGroupMode().has_value());
      CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Heterogenous);
      REQUIRE(tool.dragTargets().size() == 2u);
      CHECK(tool.dragTargets()[0].straightOnly);
      CHECK_FALSE(tool.dragTargets()[1].straightOnly);
      CHECK(tool.dragTargets()[0].lift == Catch::Approx(32.0));
      CHECK(tool.dragTargets()[0].across == Catch::Approx(32.0));
      CHECK(tool.dragTargets()[1].across == Catch::Approx(32.0));
      CHECK(tool.previewBrushCount() == 2u);

      tracker->cancel();
    }

    tool.deactivate();
  }

  SECTION("Case #3 (Identical) and Case #4 (Radial from either brush)")
  {
    auto* left = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-96, 0, 0}, {-32, 64, 64}}, "stone") | kdl::value()};
    auto* right = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{32, 0, 0}, {96, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {left, right}}});
    mdl::selectNodes(map, {left, right});

    SweepTool tool{document};
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    const auto cam = makeFront3DCam();

    // Case #3: Top-left edge on both brushes dragged RIGHT -> Identical (mode omitted in status text)
    {
      const vm::segment3d leftTopW{{-96, 0, 64}, {-96, 64, 64}};
      const vm::segment3d rightTopW{{32, 0, 64}, {32, 64, 64}};
      tool.selectEdge(left, leftTopW, false);
      tool.selectEdge(right, rightTopW, true);

      auto press = makePickedInput(controller, cam, vm::vec3d{-96, 32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);

      auto move = makeCamInput(cam, vm::vec3d{-64, 32, 64});
      move.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(move));
      REQUIRE(tool.dragGroupMode().has_value());
      CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Identical);
      CHECK(tool.dragStatusText().find("2 brushes:") != std::string::npos);
      CHECK(tool.dragStatusText().find("Identical") == std::string::npos);
      CHECK(tool.previewBrushCount() == 2u);

      tracker->cancel();
    }

    // Case #4 Top: Left top-west edge + Right top-east edge dragged diagonally DOWN-RIGHT
    {
      const vm::segment3d leftTopW{{-96, 0, 64}, {-96, 64, 64}};
      const vm::segment3d rightTopE{{96, 0, 64}, {96, 64, 64}};
      tool.selectEdge(left, leftTopW, false);
      tool.selectEdge(right, rightTopE, true);

      // Grab left brush
      {
        auto press = makePickedInput(controller, cam, vm::vec3d{-96, 32, 64});
        auto tracker = controller.acceptMouseDrag(press);
        REQUIRE(tracker != nullptr);

        auto move = makeCamInput(cam, vm::vec3d{-64, 32, 32});
        move.mouseDown(MouseButtons::Left);
        REQUIRE(tracker->update(move));
        REQUIRE(tool.dragGroupMode().has_value());
        CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Radial);
        REQUIRE(tool.dragTargets().size() == 2u);
        CHECK(
          left->brush().face(tool.dragTargets()[0].faceIndex).normal()
          == vm::approx{vm::vec3d{0, 0, 1}});
        CHECK(
          right->brush().face(tool.dragTargets()[1].faceIndex).normal()
          == vm::approx{vm::vec3d{1, 0, 0}});
        CHECK(tool.previewBrushCount() == 2u);
        tracker->cancel();
      }

      // Grab right brush -> identical coherent faces!
      {
        auto press = makePickedInput(controller, cam, vm::vec3d{96, 32, 64});
        auto tracker = controller.acceptMouseDrag(press);
        REQUIRE(tracker != nullptr);

        auto move = makeCamInput(cam, vm::vec3d{128, 32, 32});
        move.mouseDown(MouseButtons::Left);
        REQUIRE(tracker->update(move));
        REQUIRE(tool.dragGroupMode().has_value());
        CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Radial);
        REQUIRE(tool.dragTargets().size() == 2u);
        CHECK(
          right->brush().face(tool.dragTargets()[0].faceIndex).normal()
          == vm::approx{vm::vec3d{1, 0, 0}});
        CHECK(
          left->brush().face(tool.dragTargets()[1].faceIndex).normal()
          == vm::approx{vm::vec3d{0, 0, 1}});
        tracker->cancel();
      }
    }

    // Case #4 Bottom: Left bottom-west edge + Right top-west edge dragged diagonally UP-RIGHT
    {
      const vm::segment3d leftBotW{{-96, 0, 0}, {-96, 64, 0}};
      const vm::segment3d rightTopW{{32, 0, 64}, {32, 64, 64}};
      tool.selectEdge(left, leftBotW, false);
      tool.selectEdge(right, rightTopW, true);

      auto press = makePickedInput(controller, cam, vm::vec3d{-96, 32, 0});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);

      auto move = makeCamInput(cam, vm::vec3d{-64, 32, 32});
      move.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(move));
      REQUIRE(tool.dragGroupMode().has_value());
      CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Radial);
      REQUIRE(tool.dragTargets().size() == 2u);
      CHECK(
        left->brush().face(tool.dragTargets()[0].faceIndex).normal()
        == vm::approx{vm::vec3d{-1, 0, 0}});
      CHECK(
        right->brush().face(tool.dragTargets()[1].faceIndex).normal()
        == vm::approx{vm::vec3d{0, 0, 1}});
      CHECK(tool.previewBrushCount() == 2u);
      tracker->cancel();
    }

    tool.deactivate();
  }

  SECTION("4-pillar Convergent Mirrored & Cyclic Radial Swirl in 2D ortho and 3D perspective")
  {
    auto* west = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-128, -32, 0}, {-64, 32, 64}}, "stone") | kdl::value()};
    auto* east = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{64, -32, 0}, {128, 32, 64}}, "stone") | kdl::value()};
    auto* south = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-32, -128, 0}, {32, -64, 64}}, "stone") | kdl::value()};
    auto* north = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-32, 64, 0}, {32, 128, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {west, east, south, north}}});
    mdl::selectNodes(map, {west, east, south, north});

    SweepTool tool{document};
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    // 4-pillar convergent in Top-2D ortho
    {
      const auto topCam = makeCenteredTop2DCam();
      tool.selectEdge(west, vm::segment3d{{-128, -32, 64}, {-128, 32, 64}}, false);
      tool.selectEdge(east, vm::segment3d{{128, -32, 64}, {128, 32, 64}}, true);
      tool.selectEdge(south, vm::segment3d{{-32, -128, 64}, {32, -128, 64}}, true);
      tool.selectEdge(north, vm::segment3d{{-32, 128, 64}, {32, 128, 64}}, true);
      REQUIRE(tool.selectedBrushCount() == 4u);

      auto press = makePickedInput(controller, topCam, vm::vec3d{-128, 0, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);

      auto moveIn = makeCamInput(topCam, vm::vec3d{-96, 0, 64});
      moveIn.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveIn));
      REQUIRE(tool.dragGroupMode().has_value());
      CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Mirrored);
      REQUIRE(tool.dragTargets().size() == 4u);
      for (const auto& t : tool.dragTargets())
      {
        CHECK(t.across == Catch::Approx(32.0));
      }
      CHECK(tool.previewBrushCount() == 4u);
      tracker->cancel();
    }

    // 4-pillar convergent in Overhead-3D perspective + Alt-lift
    {
      const auto cam3D = makeOverhead3DCam();
      auto press = makePickedInput(controller, cam3D, vm::vec3d{-128, 0, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);

      auto moveIn = makeCamInput(cam3D, vm::vec3d{-96, 0, 64});
      moveIn.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveIn));
      CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Mirrored);
      CHECK(tool.dragTargets()[0].across == Catch::Approx(32.0));

      // Hold Alt and lift vertically by 48 (lift = 32 + 48 = 80 -> riser + curve on all 4 pillars)
      auto altPress = moveIn;
      altPress.setModifierKeys(ModifierKeys::Alt);
      tracker->modifierKeyChange(altPress);
      auto altLift = makeCamInput(cam3D, vm::vec3d{-96, 0, 112});
      altLift.mouseDown(MouseButtons::Left);
      altLift.setModifierKeys(ModifierKeys::Alt);
      REQUIRE(tracker->update(altLift));
      CHECK(tool.dragTargets()[0].lift > 32.0);
      CHECK(tool.dragTargets()[3].lift == Catch::Approx(tool.dragTargets()[0].lift));
      tracker->cancel();
    }

    // 4-pillar Cyclic Tangential Radial Swirl in Top-2D ortho
    {
      const auto topCam = makeCenteredTop2DCam();
      // CCW tangential edges on the 4 pillars: east south-edge, north east-edge, west north-edge, south west-edge
      tool.selectEdge(east, vm::segment3d{{64, -32, 64}, {128, -32, 64}}, false);
      tool.selectEdge(north, vm::segment3d{{32, 64, 64}, {32, 128, 64}}, true);
      tool.selectEdge(west, vm::segment3d{{-128, 32, 64}, {-64, 32, 64}}, true);
      tool.selectEdge(south, vm::segment3d{{-32, -128, 64}, {-32, -64, 64}}, true);

      auto press = makePickedInput(controller, topCam, vm::vec3d{96, -32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);

      auto moveCCW = makeCamInput(topCam, vm::vec3d{96, 0, 64});
      moveCCW.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveCCW));
      REQUIRE(tool.dragGroupMode().has_value());
      CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Radial);
      REQUIRE(tool.dragTargets().size() == 4u);
      for (const auto& t : tool.dragTargets())
      {
        CHECK(t.across == Catch::Approx(32.0));
      }
      CHECK(tool.previewBrushCount() == 4u);
      tracker->cancel();
    }

    tool.deactivate();
  }

  SECTION("Single-transaction commit preserves per-brush groups, materials/UVs, undo/redo, and cancels on mid-drag lock/removal")
  {
    auto makeStyledBrush = [&](const vm::bbox3d& bounds, const std::string& topMat, const float scaleX) {
      auto brush =
        builder.createCuboid(bounds, "side", "side", "side", "side", topMat, "bottom")
        | kdl::value();
      for (auto& face : brush.faces())
      {
        if (face.materialName() == topMat)
        {
          auto uv = face.uvAttributes();
          uv.scale = vm::vec2f{scaleX, 1.0f};
          REQUIRE(face.setUvAttributes(uv).is_success());
        }
      }
      return new mdl::BrushNode{std::move(brush)};
    };

    auto* brushA = makeStyledBrush(vm::bbox3d{{-96, 0, 0}, {-32, 64, 64}}, "mat_a", 2.0f);
    auto* brushB = makeStyledBrush(vm::bbox3d{{32, 0, 0}, {96, 64, 64}}, "mat_b", 3.0f);
    auto* groupA = new mdl::GroupNode{mdl::Group{"GroupA"}};
    auto* groupB = new mdl::GroupNode{mdl::Group{"GroupB"}};
    groupA->addChild(brushA);
    groupB->addChild(brushB);
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {groupA, groupB}}});
    mdl::selectNodes(map, {brushA, brushB});

    SweepTool tool{document};
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    const auto cam = makeFront3DCam();
    const vm::segment3d edgeA{{-96, 0, 64}, {-96, 64, 64}};
    const vm::segment3d edgeB{{32, 0, 64}, {32, 64, 64}};
    tool.selectEdge(brushA, edgeA, false);
    tool.selectEdge(brushB, edgeB, true);

    // Mid-drag locking of secondary brush cancels drag cleanly
    {
      auto press = makePickedInput(controller, cam, vm::vec3d{-96, 32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);
      auto move = makeCamInput(cam, vm::vec3d{-64, 32, 64});
      move.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(move));
      CHECK(tool.dragging());

      mdl::lockNodes(map, {brushB});
      CHECK_FALSE(tool.dragging());
      CHECK_FALSE(tool.hasPreview());
      mdl::unlockNodes(map, {brushB});
      mdl::selectNodes(map, {brushA, brushB});
    }

    // Re-select edges, drag and commit in one Sweep transaction
    tool.selectEdge(brushA, edgeA, false);
    tool.selectEdge(brushB, edgeB, true);
    {
      auto press = makePickedInput(controller, cam, vm::vec3d{-96, 32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);
      auto move = makeCamInput(cam, vm::vec3d{-64, 32, 64});
      move.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(move));
      REQUIRE(tool.previewBrushCount() == 2u);

      tracker->end(move);
      CHECK_FALSE(tool.dragging());
      CHECK_FALSE(tool.hasPreview());
      CHECK_FALSE(tool.hasSelectedEdges());

      // Each generated brush was added under its source brush's group!
      REQUIRE(groupA->childCount() == 2u);
      REQUIRE(groupB->childCount() == 2u);

      auto* addedA = dynamic_cast<mdl::BrushNode*>(groupA->children().back());
      auto* addedB = dynamic_cast<mdl::BrushNode*>(groupB->children().back());
      REQUIRE(addedA != nullptr);
      REQUIRE(addedB != nullptr);

      bool foundMatA = false;
      for (const auto& f : addedA->brush().faces())
      {
        if (f.materialName() == "mat_a")
        {
          foundMatA = true;
          CHECK(f.uvAttributes().scale.x() == Catch::Approx(2.0f));
        }
      }
      CHECK(foundMatA);

      bool foundMatB = false;
      for (const auto& f : addedB->brush().faces())
      {
        if (f.materialName() == "mat_b")
        {
          foundMatB = true;
          CHECK(f.uvAttributes().scale.x() == Catch::Approx(3.0f));
        }
      }
      CHECK(foundMatB);

      // Single undo removes BOTH committed brushes; redo restores both!
      REQUIRE(map.canUndoCommand());
      map.undoCommand();
      CHECK(groupA->childCount() == 1u);
      CHECK(groupB->childCount() == 1u);

      REQUIRE(map.canRedoCommand());
      map.redoCommand();
      CHECK(groupA->childCount() == 2u);
      CHECK(groupB->childCount() == 2u);
    }

    // Mid-drag removal of secondary brush cancels drag cleanly
    mdl::selectNodes(map, {brushA, brushB});
    tool.selectEdge(brushA, edgeA, false);
    tool.selectEdge(brushB, edgeB, true);
    {
      auto press = makePickedInput(controller, cam, vm::vec3d{-96, 32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);
      auto move = makeCamInput(cam, vm::vec3d{-64, 32, 64});
      move.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(move));
      CHECK(tool.dragging());

      mdl::removeNodes(map, {brushB});
      CHECK_FALSE(tool.dragging());
      CHECK_FALSE(tool.hasPreview());
    }

    tool.deactivate();
  }

  SECTION("Front-2D (XZ) orthographic view handles end-on edges and allowBehindOrigin across Cases #1-#4")
  {
    auto* left = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-96, 0, 0}, {-32, 64, 64}}, "stone") | kdl::value()};
    auto* right = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{32, 0, 0}, {96, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {left, right}}});
    mdl::selectNodes(map, {left, right});

    SweepTool tool{document};
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    // Front-2D orthographic camera looking along +Y (edges along Y are end-on)
    const gl::OrthographicCamera front2DCam{
      1.0f,
      8000.0f,
      gl::Camera::Viewport{0, 0, 800, 600},
      vm::vec3f{0.0f, -400.0f, 32.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f},
      vm::vec3f{0.0f, 0.0f, 1.0f}};

    const vm::segment3d leftInner{{-32, 0, 64}, {-32, 64, 64}};
    const vm::segment3d rightInner{{32, 0, 64}, {32, 64, 64}};
    tool.selectEdge(left, leftInner, false);
    tool.selectEdge(right, rightInner, true);

    // Case #1 Mirrored in Front-2D ortho (also verify allowBehindOrigin when ray.origin is past grabPoint)
    {
      auto press = makePickedInput(controller, front2DCam, vm::vec3d{-32, 32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);
      auto moveDown = makeCamInput(front2DCam, vm::vec3d{-16, 32, 16});
      moveDown.mouseDown(MouseButtons::Left);
      // Shift orthographic ray origin past the grab plane (s < 0) to verify allowBehindOrigin
      const vm::ray3d behindOriginRay{vm::vec3d{-16.0, 200.0, 16.0}, vm::vec3d{0.0, 1.0, 0.0}};
      moveDown.setPickRequest(PickRequest{behindOriginRay, front2DCam});
      REQUIRE(tracker->update(moveDown));
      REQUIRE(tool.dragGroupMode().has_value());
      CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Mirrored);
      CHECK(tool.dragTargets()[0].across == Catch::Approx(48.0));
      CHECK(tool.dragTargets()[1].across == Catch::Approx(48.0));
      CHECK(tool.dragTargets()[0].lift == Catch::Approx(16.0));
      CHECK(tool.dragTargets()[1].lift == Catch::Approx(16.0));
      CHECK(tool.previewBrushCount() == 2u);
      tracker->cancel();
    }

    // Case #2 Heterogenous reverse-grab (grab straight-extruding left brush) in Front-2D ortho
    {
      auto press = makePickedInput(controller, front2DCam, vm::vec3d{-32, 32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);
      auto moveRight = makeCamInput(front2DCam, vm::vec3d{0, 32, 64});
      moveRight.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveRight));
      REQUIRE(tool.dragGroupMode().has_value());
      CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Heterogenous);
      CHECK(tool.dragTargets()[0].straightOnly);
      CHECK_FALSE(tool.dragTargets()[1].straightOnly);
      CHECK(tool.dragTargets()[0].lift == Catch::Approx(32.0));
      CHECK(tool.dragTargets()[0].across == Catch::Approx(32.0));
      CHECK(tool.dragTargets()[1].across == Catch::Approx(32.0));

      // Expand downward along straight face inward (-z)
      auto moveExpand = makeCamInput(front2DCam, vm::vec3d{0, 32, 48});
      moveExpand.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveExpand));
      CHECK(tool.dragTargets()[0].across == Catch::Approx(48.0));
      CHECK(tool.dragTargets()[0].lift == Catch::Approx(32.0));
      tracker->cancel();
    }

    // Case #4 Top Radial in Front-2D ortho
    {
      const vm::segment3d leftTopW{{-96, 0, 64}, {-96, 64, 64}};
      const vm::segment3d rightTopE{{96, 0, 64}, {96, 64, 64}};
      tool.selectEdge(left, leftTopW, false);
      tool.selectEdge(right, rightTopE, true);

      auto press = makePickedInput(controller, front2DCam, vm::vec3d{-96, 32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);
      auto moveDiag = makeCamInput(front2DCam, vm::vec3d{-64, 32, 32});
      moveDiag.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveDiag));
      REQUIRE(tool.dragGroupMode().has_value());
      CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Radial);
      CHECK(tool.dragTargets()[0].across == Catch::Approx(32.0));
      CHECK(tool.dragTargets()[1].across == Catch::Approx(32.0));
      CHECK(tool.previewBrushCount() == 2u);
      tracker->cancel();
    }

    tool.deactivate();
  }

  SECTION("Angled Case #4 Top (50 deg yaw-rotated right brush) sweeps both brushes cleanly in 3D")
  {
    auto* left = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-96, 0, 0}, {-32, 64, 64}}, "stone") | kdl::value()};
    auto rightBrush =
      builder.createCuboid(vm::bbox3d{{32, 0, 0}, {96, 64, 64}}, "stone") | kdl::value();
    const vm::vec3d rightCenter{64.0, 32.0, 32.0};
    const auto rotMat =
      vm::translation_matrix(rightCenter)
      * vm::rotation_matrix(vm::vec3d{0.0, 0.0, 1.0}, vm::to_radians(50.0))
      * vm::translation_matrix(-rightCenter);
    REQUIRE(rightBrush.transform(map.worldBounds(), rotMat, false).is_success());
    auto* right = new mdl::BrushNode{std::move(rightBrush)};

    mdl::addNodes(map, {{&mdl::parentForNodes(map), {left, right}}});
    mdl::selectNodes(map, {left, right});

    // Find the rotated top-east edge on the right brush (z == 64, highest x midpoint)
    vm::segment3d rightTopEast;
    double bestMidX = -std::numeric_limits<double>::infinity();
    for (const auto* edge : right->brush().edges())
    {
      const auto seg = edge->segment();
      if (
        std::abs(seg.start().z() - 64.0) < 1e-3 && std::abs(seg.end().z() - 64.0) < 1e-3
        && seg.center().x() > bestMidX)
      {
        bestMidX = seg.center().x();
        rightTopEast = seg;
      }
    }

    SweepTool tool{document};
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    const auto cam = makeFront3DCam();
    const vm::segment3d leftTopW{{-96, 0, 64}, {-96, 64, 64}};
    tool.selectEdge(left, leftTopW, false);
    tool.selectEdge(right, rightTopEast, true);
    REQUIRE(tool.selectedBrushCount() == 2u);

    auto press = makePickedInput(controller, cam, vm::vec3d{-96, 32, 64});
    auto tracker = controller.acceptMouseDrag(press);
    REQUIRE(tracker != nullptr);

    auto moveDiag = makeCamInput(cam, vm::vec3d{-64, 32, 32});
    moveDiag.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(moveDiag));
    REQUIRE(tool.dragGroupMode().has_value());
    CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Radial);
    REQUIRE(tool.dragTargets().size() == 2u);
    CHECK(
      left->brush().face(tool.dragTargets()[0].faceIndex).normal()
      == vm::approx{vm::vec3d{0.0, 0.0, 1.0}});
    const vm::vec3d expectedSideNormal{
      std::sin(vm::to_radians(50.0)), -std::cos(vm::to_radians(50.0)), 0.0};
    CHECK(
      right->brush().face(tool.dragTargets()[1].faceIndex).normal()
      == vm::approx{expectedSideNormal});
    CHECK(tool.dragTargets()[0].across > 16.0);
    CHECK(tool.dragTargets()[1].across > 16.0);
    CHECK(tool.previewBrushCount() == 2u);

    tracker->cancel();

    // Carbon H2: Non-parallel-edge straightOnly drag along +Z must NOT lock into dead FacePlane
    auto moveUp = makeCamInput(cam, vm::vec3d{-96, 32, 112});
    moveUp.mouseDown(MouseButtons::Left);
    auto upTracker = controller.acceptMouseDrag(press);
    REQUIRE(upTracker != nullptr);
    REQUIRE(upTracker->update(moveUp));
    REQUIRE(tool.dragTargets().size() == 2u);
    CHECK(tool.dragTargets()[0].straightOnly);
    CHECK(tool.dragTargets()[1].straightOnly);
    CHECK(tool.dragTargets()[0].lift > 16.0);
    CHECK(tool.dragTargets()[1].lift > 16.0);
    CHECK(tool.previewBrushCount() == 2u);
    upTracker->cancel();

    tool.deactivate();
  }

  SECTION("Multi-brush Alt-lift lifecycle, Alt+Wheel reset, Top-2D Alt hold, and grazing ray safety")
  {
    auto* west = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-128, -32, 0}, {-64, 32, 64}}, "stone") | kdl::value()};
    auto* east = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{64, -32, 0}, {128, 32, 64}}, "stone") | kdl::value()};
    auto* south = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-32, -128, 0}, {32, -64, 64}}, "stone") | kdl::value()};
    auto* north = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-32, 64, 0}, {32, 128, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {west, east, south, north}}});
    mdl::selectNodes(map, {west, east, south, north});

    SweepTool tool{document};
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    tool.selectEdge(west, vm::segment3d{{-128, -32, 64}, {-128, 32, 64}}, false);
    tool.selectEdge(east, vm::segment3d{{128, -32, 64}, {128, 32, 64}}, true);
    tool.selectEdge(south, vm::segment3d{{-32, -128, 64}, {32, -128, 64}}, true);
    tool.selectEdge(north, vm::segment3d{{-32, 128, 64}, {32, 128, 64}}, true);

    // Overhead-3D FacePlane: Alt press, lift, Alt+Wheel (no jump!), Alt release (no jump!), grazing ray
    {
      const auto cam3D = makeOverhead3DCam();
      auto press = makePickedInput(controller, cam3D, vm::vec3d{-128, 0, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);

      auto moveIn = makeCamInput(cam3D, vm::vec3d{-96, 0, 64});
      moveIn.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveIn));
      CHECK(tool.dragTargets()[0].across == Catch::Approx(32.0));
      CHECK(tool.dragTargets()[0].lift == Catch::Approx(0.0));

      // Holding Alt without moving does not jump lift
      auto altPress = moveIn;
      altPress.setModifierKeys(ModifierKeys::Alt);
      tracker->modifierKeyChange(altPress);
      REQUIRE(tracker->update(altPress));
      CHECK(tool.dragTargets()[0].across == Catch::Approx(32.0));
      CHECK(tool.dragTargets()[0].lift == Catch::Approx(0.0));

      // Lift vertically with Alt held
      auto altLift = makeCamInput(cam3D, vm::vec3d{-96, 0, 112});
      altLift.mouseDown(MouseButtons::Left);
      altLift.setModifierKeys(ModifierKeys::Alt);
      REQUIRE(tracker->update(altLift));
      const double liftedVal = tool.dragTargets()[0].lift;
      CHECK(liftedVal > 32.0);
      CHECK(tool.dragTargets()[3].lift == Catch::Approx(liftedVal));

      // Alt+Wheel adjusts ArcTurnAngle AND resets m_inAltLift without jumping lift on tiny jitter
      auto altWheel = altLift;
      altWheel.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
      tracker->mouseScroll(altWheel);
      CHECK(tool.arcTurnAngle() == Catch::Approx(105.0));
      auto tinyJitter = altLift;
      tinyJitter.mouseMove(altLift.mouseX() + 1.0f, altLift.mouseY() + 1.0f, 1.0f, 1.0f);
      REQUIRE(tracker->update(tinyJitter));
      CHECK(tool.dragTargets()[0].lift == Catch::Approx(liftedVal));

      // Releasing Alt keeps lift and across without jumping
      auto altRelease = altLift;
      altRelease.setModifierKeys(ModifierKeys::None);
      tracker->modifierKeyChange(altRelease);
      REQUIRE(tracker->update(altRelease));
      CHECK(tool.dragTargets()[0].across == Catch::Approx(32.0));
      CHECK(tool.dragTargets()[0].lift == Catch::Approx(liftedVal));

      // Grazing ray nearly parallel to FacePlane preserves previous finite values without rebuild
      const uint64_t buildsBeforeGraze = tool.previewBuildCount();
      auto grazing = altRelease;
      const vm::ray3d grazingRay{
        vm::vec3d{-200.0, 0.0, 64.0}, vm::normalize(vm::vec3d{1.0, 0.0, 0.01})};
      grazing.setPickRequest(PickRequest{grazingRay, cam3D});
      REQUIRE(tracker->update(grazing));
      CHECK(std::isfinite(tool.dragTargets()[0].across));
      CHECK(std::isfinite(tool.dragTargets()[0].lift));
      CHECK(tool.dragTargets()[0].across == Catch::Approx(32.0));
      CHECK(tool.dragTargets()[0].lift == Catch::Approx(liftedVal));
      CHECK(tool.previewBuildCount() == buildsBeforeGraze);

      tracker->cancel();
      tool.setArcTurnAngle(SweepTool::DefaultArcTurnAngle);
    }

    // Alt held BEFORE drag starts in Overhead-3D FacePlane does not jump or produce NaN
    {
      const auto cam3D = makeOverhead3DCam();
      auto press = makePickedInput(controller, cam3D, vm::vec3d{-128, 0, 64});
      press.setModifierKeys(ModifierKeys::Alt);
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);

      auto moveResolve = makeCamInput(cam3D, vm::vec3d{-96, 0, 64});
      moveResolve.mouseDown(MouseButtons::Left);
      moveResolve.setModifierKeys(ModifierKeys::Alt);
      REQUIRE(tracker->update(moveResolve));
      REQUIRE(tool.dragTargets().size() == 4u);
      CHECK(tool.dragTargets()[0].across == Catch::Approx(0.0));
      CHECK(tool.dragTargets()[0].lift == Catch::Approx(0.0));

      // Releasing Alt lets across grow smoothly from 0 at the release point
      auto releaseAlt = moveResolve;
      releaseAlt.setModifierKeys(ModifierKeys::None);
      tracker->modifierKeyChange(releaseAlt);
      REQUIRE(tracker->update(releaseAlt));
      CHECK(tool.dragTargets()[0].across == Catch::Approx(0.0));
      auto moveFurther = makeCamInput(cam3D, vm::vec3d{-64, 0, 64});
      moveFurther.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveFurther));
      CHECK(tool.dragTargets()[0].across == Catch::Approx(32.0));

      tracker->cancel();
    }

    // Top-2D ortho: holding Alt on FacePlane safely preserves previous values (vertical plane is edge-on)
    {
      const auto topCam = makeCenteredTop2DCam();
      auto press = makePickedInput(controller, topCam, vm::vec3d{-128, 0, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);

      auto moveIn = makeCamInput(topCam, vm::vec3d{-96, 0, 64});
      moveIn.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveIn));
      CHECK(tool.dragTargets()[0].across == Catch::Approx(32.0));

      auto altMove = makeCamInput(topCam, vm::vec3d{-96, 48, 64});
      altMove.mouseDown(MouseButtons::Left);
      altMove.setModifierKeys(ModifierKeys::Alt);
      tracker->modifierKeyChange(altMove);
      REQUIRE(tracker->update(altMove));
      CHECK(std::isfinite(tool.dragTargets()[0].across));
      CHECK(std::isfinite(tool.dragTargets()[0].lift));
      CHECK(tool.dragTargets()[0].across == Catch::Approx(32.0));
      CHECK(tool.dragTargets()[0].lift == Catch::Approx(0.0));

      tracker->cancel();
    }

    tool.deactivate();
  }

  SECTION("Multi-brush caching (Straight-only & Fold+Straight ArcTurn, grid/material changes), partial prune, and zero-geometry endDrag")
  {
    auto* brushA = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-96, 0, 0}, {-32, 64, 64}}, "stone") | kdl::value()};
    auto* brushB = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{32, 0, 0}, {96, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushA, brushB}}});
    mdl::selectNodes(map, {brushA, brushB});

    SweepTool tool{document};
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    const auto cam = makeFront3DCam();
    const vm::segment3d edgeA{{-32, 0, 64}, {-32, 64, 64}};
    const vm::segment3d edgeB{{96, 0, 64}, {96, 64, 64}};

    // 1. Straight-only multi-drag skips ALL setArcTurnAngle rebuilds
    tool.selectEdge(brushA, edgeA, false);
    tool.selectEdge(brushB, edgeB, true);
    {
      auto press = makePickedInput(controller, cam, vm::vec3d{-32, 32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);
      auto moveRight = makeCamInput(cam, vm::vec3d{0, 32, 64});
      moveRight.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveRight));
      REQUIRE(tool.dragTargets().size() == 2u);
      CHECK(tool.dragTargets()[0].straightOnly);
      CHECK(tool.dragTargets()[1].straightOnly);
      CHECK(tool.previewBrushCount() == 2u);

      const uint64_t buildsBefore = tool.previewBuildCount();
      tool.setArcTurnAngle(75.0);
      CHECK(tool.previewBuildCount() == buildsBefore);
      tool.setArcTurnAngle(120.0);
      CHECK(tool.previewBuildCount() == buildsBefore);
      tool.setArcTurnAngle(SweepTool::DefaultArcTurnAngle);

      // setSnapToGrid and gridDidChange rebuild cleanly during multi-drag
      tool.setSnapToGrid(false);
      CHECK(tool.previewBuildCount() == buildsBefore + 1u);
      tool.setSnapToGrid(true);
      CHECK(tool.previewBuildCount() == buildsBefore + 2u);
      map.grid().setSize(4); // 16-unit grid
      CHECK(tool.previewBuildCount() == buildsBefore + 3u);
      map.grid().setSize(3); // restore 8-unit grid

      // Zero-geometry endDrag returns false without adding an empty undo transaction
      const auto undoCountBefore = map.canUndoCommand();
      auto moveZero = makeCamInput(cam, vm::vec3d{-32, 32, 64});
      moveZero.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveZero));
      CHECK_FALSE(tool.hasPreview());
      const bool committed = tool.endDrag();
      CHECK_FALSE(committed);
      CHECK(map.canUndoCommand() == undoCountBefore);
    }

    // 2. Fold + Straight multi-drag skips setArcTurnAngle > 90 deg, rebuilds <= 90 deg
    {
      const vm::segment3d bTopW{{32, 0, 64}, {32, 64, 64}};
      const vm::segment3d bTopE{{96, 0, 64}, {96, 64, 64}};
      tool.selectEdge(brushA, edgeA, false);
      tool.selectEdge(brushB, bTopW, true);
      tool.selectEdge(brushB, bTopE, true);
      REQUIRE(tool.sharedFaceForBrush(brushB).has_value());

      auto press = makePickedInput(controller, cam, vm::vec3d{32, 32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);
      auto moveRight = makeCamInput(cam, vm::vec3d{64, 32, 64});
      moveRight.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(moveRight));
      REQUIRE(tool.dragTargets().size() == 2u);
      CHECK_FALSE(tool.dragTargets()[0].straightOnly);
      CHECK(tool.dragTargets()[1].straightOnly);

      const uint64_t buildsBefore = tool.previewBuildCount();
      tool.setArcTurnAngle(120.0);
      CHECK(tool.previewBuildCount() == buildsBefore); // Fold + Straight ignores > 90 deg
      tool.setArcTurnAngle(75.0);
      CHECK(tool.previewBuildCount() == buildsBefore + 1u); // Fold responds to < 90 deg
      tool.setArcTurnAngle(SweepTool::DefaultArcTurnAngle);

      // Material collection reload clears and restores multi-brush preview cleanly
      const size_t previewBeforeMat = tool.previewBrushCount();
      REQUIRE(previewBeforeMat >= 2u);
      document.materialCollectionsWillChangeNotifier();
      CHECK_FALSE(tool.hasPreview());
      document.materialCollectionsDidChangeNotifier();
      CHECK(tool.previewBrushCount() == previewBeforeMat);

      tracker->cancel();
    }

    // 3. Partial prune: deselecting brushA keeps brushB's 2 edges and restores sharedFace()
    {
      const vm::segment3d bTopW{{32, 0, 64}, {32, 64, 64}};
      const vm::segment3d bTopE{{96, 0, 64}, {96, 64, 64}};
      tool.selectEdge(brushA, edgeA, false);
      tool.selectEdge(brushB, bTopW, true);
      tool.selectEdge(brushB, bTopE, true);
      REQUIRE(tool.selectedBrushCount() == 2u);
      CHECK_FALSE(tool.sharedFace().has_value());

      mdl::deselectNodes(map, {brushA});
      CHECK(tool.selectedBrushCount() == 1u);
      CHECK(tool.selectedEdgeCount() == 2u);
      CHECK(tool.isEdgeSelected(brushB, bTopW));
      CHECK(tool.isEdgeSelected(brushB, bTopE));
      REQUIRE(tool.sharedFace().has_value());
      CHECK(tool.sharedFace()->brushNode == brushB);
    }

    // 4. Topology-breaking edit on brushA drops brushA's edge while keeping brushB intact
    {
      mdl::selectNodes(map, {brushA, brushB});
      const vm::segment3d bTopW{{32, 0, 64}, {32, 64, 64}};
      tool.selectEdge(brushA, edgeA, false);
      tool.selectEdge(brushB, bTopW, true);
      REQUIRE(tool.selectedBrushCount() == 2u);

      // Remove a vertex of brushA's selected edge; brushB's selected edge must survive
      REQUIRE(mdl::removeVertices(map, "Remove Vertex", {vm::vec3d{-32.0, 0.0, 64.0}}));
      CHECK(tool.selectedBrushCount() == 1u);
      CHECK(tool.selectedEdgeCount() == 1u);
      CHECK_FALSE(tool.isEdgeSelected(brushA, edgeA));
      CHECK(tool.isEdgeSelected(brushB, bTopW));
    }

    // 5. Carbon L2: Mid-drag brush deselection + cancelDrag() prunes stale edge on unselected brush
    {
      mdl::selectNodes(map, {brushA, brushB});
      const vm::segment3d aTopN{{-96, 64, 64}, {-32, 64, 64}};
      const vm::segment3d bTopW{{32, 0, 64}, {32, 64, 64}};
      tool.selectEdge(brushA, aTopN, false);
      tool.selectEdge(brushB, bTopW, true);
      REQUIRE(tool.selectedBrushCount() == 2u);

      auto press = makePickedInput(controller, cam, vm::vec3d{32, 32, 64});
      auto tracker = controller.acceptMouseDrag(press);
      REQUIRE(tracker != nullptr);
      mdl::deselectNodes(map, {brushA});
      tracker->cancel();
      CHECK(tool.selectedBrushCount() == 1u);
      CHECK_FALSE(tool.isEdgeSelected(brushA, aTopN));
      CHECK(tool.isEdgeSelected(brushB, bTopW));
    }

    tool.deactivate();
  }

  SECTION("Carbon H1 & M3: 35-deg 3D 4-pillar south grab and multi-brush Fold Alt-lift stability")
  {
    auto* westPillar = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-160, -32, 0}, {-96, 32, 64}}, "stone")
      | kdl::value()};
    auto* eastPillar = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{96, -32, 0}, {160, 32, 64}}, "stone")
      | kdl::value()};
    auto* southPillar = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-32, -160, 0}, {32, -96, 64}}, "stone")
      | kdl::value()};
    auto* northPillar = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-32, 96, 0}, {32, 160, 64}}, "stone")
      | kdl::value()};
    mdl::addNodes(
      map, {{&mdl::parentForNodes(map), {westPillar, eastPillar, southPillar, northPillar}}});
    mdl::selectNodes(map, {westPillar, eastPillar, southPillar, northPillar});

    SweepTool tool{document};
    SweepToolController controller{tool};
    REQUIRE(tool.activate());

    // 35-deg pitched 3D camera where southPillar's South wall faces camera more directly than Top
    const vm::vec3f dir35 = vm::normalize(vm::vec3f{0.0f, 0.819f, -0.574f});
    const vm::vec3f right35 = vm::normalize(vm::cross(dir35, vm::vec3f{0.0f, 0.0f, 1.0f}));
    const vm::vec3f up35 = vm::cross(right35, dir35);
    const gl::PerspectiveCamera cam35{
      90.0f,
      1.0f,
      8000.0f,
      gl::Camera::Viewport{0, 0, 800, 600},
      vm::vec3f{0.0f, -420.0f, 340.0f},
      dir35,
      up35};

    tool.selectEdge(westPillar, vm::segment3d{{-160, -32, 64}, {-160, 32, 64}}, false);
    tool.selectEdge(eastPillar, vm::segment3d{{160, -32, 64}, {160, 32, 64}}, true);
    tool.selectEdge(southPillar, vm::segment3d{{-32, -160, 64}, {32, -160, 64}}, true);
    tool.selectEdge(northPillar, vm::segment3d{{-32, 160, 64}, {32, 160, 64}}, true);
    REQUIRE(tool.selectedBrushCount() == 4u);

    // Grab camera-facing southPillar outer edge and drag inward (+Y) toward origin
    auto pressS = makePickedInput(controller, cam35, vm::vec3d{0, -160, 64});
    auto trackerS = controller.acceptMouseDrag(pressS);
    REQUIRE(trackerS != nullptr);
    auto moveIn = makeCamInput(cam35, vm::vec3d{0, -120, 64});
    moveIn.mouseDown(MouseButtons::Left);
    REQUIRE(trackerS->update(moveIn));
    REQUIRE(tool.dragGroupMode().has_value());
    CHECK(*tool.dragGroupMode() == mdl::MultiSweepGroupMode::Mirrored);
    REQUIRE(tool.dragTargets().size() == 4u);
    for (const auto& t : tool.dragTargets())
    {
      CHECK(t.brushNode->brush().face(t.faceIndex).normal() == vm::approx{vm::vec3d{0, 0, 1}});
      CHECK(t.across >= 32.0);
    }
    trackerS->cancel();

    // Carbon M3: Multi-brush Fold Alt-lift in FacePlane starts from m_faceLift (0), not min(across, reach)
    const auto camOver = makeOverhead3DCam();
    mdl::deselectAll(map);
    mdl::selectNodes(map, {westPillar, eastPillar});
    tool.selectEdge(westPillar, vm::segment3d{{-160, -32, 64}, {-160, 32, 64}}, false);
    tool.selectEdge(westPillar, vm::segment3d{{-96, -32, 64}, {-96, 32, 64}}, true);
    tool.selectEdge(eastPillar, vm::segment3d{{96, -32, 64}, {96, 32, 64}}, true);
    tool.selectEdge(eastPillar, vm::segment3d{{160, -32, 64}, {160, 32, 64}}, true);
    REQUIRE(tool.selectedBrushCount() == 2u);

    auto pressFold = makePickedInput(controller, camOver, vm::vec3d{-160, 0, 64});
    auto trackerFold = controller.acceptMouseDrag(pressFold);
    REQUIRE(trackerFold != nullptr);
    auto dragFold = makeCamInput(camOver, vm::vec3d{-128, 0, 64});
    dragFold.mouseDown(MouseButtons::Left);
    REQUIRE(trackerFold->update(dragFold));
    REQUIRE(tool.dragTargets().size() == 2u);
    REQUIRE(tool.dragTargets()[0].across == Catch::Approx(32.0));
    CHECK(tool.dragTargets()[0].lift == Catch::Approx(0.0));

    // Hold Alt and nudge slightly upward: lift must start near 0, NOT jump by +32!
    auto altDown = dragFold;
    altDown.setModifierKeys(ModifierKeys::Alt);
    trackerFold->modifierKeyChange(altDown);
    auto altNudge = makeCamInput(camOver, vm::vec3d{-128, 0, 72});
    altNudge.mouseDown(MouseButtons::Left);
    altNudge.setModifierKeys(ModifierKeys::Alt);
    REQUIRE(trackerFold->update(altNudge));
    CHECK(tool.dragTargets()[0].lift <= 16.0);
    CHECK(tool.dragTargets()[1].lift <= 16.0);

    trackerFold->cancel();
    tool.deactivate();
  }
}

TEST_CASE("SweepTool.CtrlScrollAdjustsElbowSegments")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  map.grid().setSize(3); // 8-unit grid
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* brush = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {brush}}});
  mdl::selectNodes(map, {brush});

  SweepTool tool{document};
  SweepToolController controller{tool};
  REQUIRE(tool.activate());

  CHECK(tool.elbowSegments() == 1);
  CHECK(tool.dragParamsText().find("Elbow: Straight") != std::string::npos);

  const vm::segment3d edgeSeg{{0, 0, 64}, {64, 0, 64}};
  tool.selectEdge(brush, edgeSeg, false);

  const auto cam = makeFrontAbove3DCamera();
  auto press = makePickedInput(controller, cam, vm::vec3d{32, 0, 64});
  auto tracker = controller.acceptMouseDrag(press);
  REQUIRE(tracker != nullptr);

  // Ctrl+Scroll increments elbowSegments without altering steps
  const int initialSteps = tool.steps();
  auto scrollUp = press;
  scrollUp.setModifierKeys(ModifierKeys::CtrlCmd);
  scrollUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f);
  tracker->mouseScroll(scrollUp);
  CHECK(tool.elbowSegments() == 2);
  CHECK(tool.steps() == initialSteps);
  CHECK(tool.dragParamsText().find("Elbow: 2") != std::string::npos);

  // Ctrl+Scroll down decrements back to 1 (Straight)
  auto scrollDown = press;
  scrollDown.setModifierKeys(ModifierKeys::CtrlCmd);
  scrollDown.scroll(ScrollSource::Mouse, 0.0f, -3.0f);
  tracker->mouseScroll(scrollDown);
  CHECK(tool.elbowSegments() == 1);
  CHECK(tool.dragParamsText().find("Elbow: Straight") != std::string::npos);

  tracker->cancel();
  tool.deactivate();
}

} // namespace tb::ui

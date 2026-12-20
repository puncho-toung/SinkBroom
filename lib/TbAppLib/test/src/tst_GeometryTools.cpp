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

#include "TestLogger.h"
#include "base/NotifierConnection.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "gl/Camera.h"
#include "gl/FontManager.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "gl/OrthographicCamera.h"
#include "gl/PerspectiveCamera.h"
#include "gl/ShaderManager.h"
#include "gl/Shaders.h"
#include "gl/TestGl.h"
#include "gl/VboManager.h"
#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/EditorContext.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Assets.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Picking.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/TestFactory.h"
#include "mdl/WorldNode.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "ui/AssembleBrushTool.h"
#include "ui/AssembleBrushToolController2D.h"
#include "ui/AssembleBrushToolController3D.h"
#include "ui/AssemblePatchTool.h"
#include "ui/AssemblePatchToolController.h"
#include "ui/BendTool.h"
#include "ui/BendToolController.h"
#include "ui/BevelTool.h"
#include "ui/BevelToolController.h"
#include "ui/ClipTool.h"
#include "ui/ClipToolController.h"
#include "ui/DrawShapeTool.h"
#include "ui/DrawShapeToolController2D.h"
#include "ui/DrawShapeToolController3D.h"
#include "ui/ExtrudeTool.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/ScrollUtils.h"
#include "ui/ShapeVolumeDraft.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/PickRequest.h"
#include "ui/ScaleTool.h"
#include "ui/SelectionTool.h"
#include "ui/ShearTool.h"
#include "ui/SweepTool.h"
#include "ui/ToolChain.h"
#include "ui/TwistTool.h"
#include "ui/TwistToolController.h"

#include "kd/result.h"

#include "vm/approx.h"
#include "vm/bbox.h"
#include "vm/constants.h"
#include "vm/ray.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace tb::ui
{
namespace
{

mdl::PatchNode* makeFlatPatchNode(
  const vm::vec3d& origin, const double width, const double depth)
{
  std::vector<mdl::BezierPatch::Point> cps;
  cps.reserve(9u);
  for (size_t r = 0u; r < 3u; ++r)
  {
    for (size_t c = 0u; c < 3u; ++c)
    {
      const double u = static_cast<double>(c) * 0.5;
      const double v = static_cast<double>(r) * 0.5;
      cps.emplace_back(
        origin.x() + u * width,
        origin.y() + (1.0 - v) * depth,
        origin.z(),
        u,
        v);
    }
  }
  return new mdl::PatchNode{mdl::BezierPatch{3u, 3u, std::move(cps), "patch_mat"}};
}

} // namespace

TEST_CASE("GeometryTools.BevelToolDeferredCommitAndGesture")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  map.grid().setSize(3); // 8-unit grid
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* brushNode = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
  auto* patchNode = makeFlatPatchNode({128, 0, 0}, 64.0, 64.0);
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode, patchNode}}});
  mdl::selectNodes(map, {brushNode, patchNode});

  BevelTool tool{document};
  BevelToolController controller{tool};
  REQUIRE(tool.activate());

  // Set preloaded preset values and verify free-hand drag never overwrites them
  tool.setSegments(3);
  tool.setRadius(12.0);

  const vm::segment3d edge{{64, 0, 64}, {64, 64, 64}};
  tool.selectEdge(brushNode, edge, false);
  tool.selectPatchEdge(patchNode, mdl::PatchEdgeSide::Right, true);
  CHECK(tool.selectedEdgeCount() == 2u);

  const size_t initialFaces = brushNode->brush().faceCount();
  const size_t initialCols = patchNode->patch().pointColumnCount();

  // Perspective camera viewing both the top (+Z) and right (+X) faces cleanly
  const gl::PerspectiveCamera cam{
    90.0f,
    1.0f,
    8000.0f,
    gl::Camera::Viewport{0, 0, 800, 600},
    vm::vec3f{128.0f, 32.0f, 160.0f},
    vm::normalize(vm::vec3f{-80.0f, 0.0f, -96.0f}),
    vm::vec3f{0.0f, 0.0f, 1.0f}};

  auto makeCamInput = [&](const vm::vec3d& worldPt) {
    const auto winPt = cam.project(vm::vec3f{worldPt});
    const float topDownY = static_cast<float>(cam.viewport().height) - winPt.y();
    const vm::ray3d ray{cam.pickRay(winPt.x(), topDownY)};
    InputState st{winPt.x(), topDownY};
    st.setPickRequest(PickRequest{ray, cam});
    return st;
  };

  InputState downState = makeCamInput({64.0, 32.0, 64.0});
  downState.mouseDown(MouseButtons::Left);
  mdl::PickResult bevPick;
  bevPick.addHit(mdl::Hit{
    BevelTool::BrushEdgeHitType, 10.0, vm::vec3d{64, 32, 64}, BevelBrushEdge{brushNode, edge}});
  downState.setPickResult(std::move(bevPick));

  auto tracker = controller.acceptMouseDrag(downState);
  REQUIRE(tracker != nullptr);
  CHECK_FALSE(tracker->needsPickResult());
  CHECK(tool.dragging());
  CHECK_FALSE(tool.hasPreview());
  CHECK(tool.segments() == 3);
  CHECK(tool.radius() == Catch::Approx(12.0));

  // Pull 1 grid unit (8 u) across the top face -> radius = 8, automatic steps = 1
  InputState smallPull = makeCamInput({56.0, 32.0, 64.0});
  smallPull.mouseDown(MouseButtons::Left);
  REQUIRE(tracker->update(smallPull));
  CHECK(tool.hasPreview());
  CHECK(tool.dragRadius() == Catch::Approx(8.0));
  CHECK(tool.dragSegments() == 1);
  CHECK(tool.segments() == 3);
  CHECK(tool.radius() == Catch::Approx(12.0));

  // Pull 4 grid units (32 u) across the top face -> arc = 16*pi ~ 50.3 u, auto steps = 3
  InputState widePull = makeCamInput({32.0, 32.0, 64.0});
  widePull.mouseDown(MouseButtons::Left);
  REQUIRE(tracker->update(widePull));
  CHECK(tool.dragRadius() == Catch::Approx(32.0));
  CHECK(tool.dragSegments() == 3);

  // One physical wheel notch (3 lines at 3 lines/step) nudges steps by +1 (not +3),
  // and keeps that +1 offset across subsequent drag motion.
  InputState wheelUp = widePull;
  wheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
  tracker->mouseScroll(wheelUp);
  CHECK(tool.dragSegments() == 4);

  // Pull back to 3 grid units (24 u -> auto steps = 2); +1 wheel offset stays active -> 3
  InputState medPull = makeCamInput({40.0, 32.0, 64.0});
  medPull.mouseDown(MouseButtons::Left);
  REQUIRE(tracker->update(medPull));
  CHECK(tool.dragRadius() == Catch::Approx(24.0));
  CHECK(tool.dragSegments() == 3);

  // Preloaded preset values MUST remain untouched throughout the drag
  CHECK(tool.segments() == 3);
  CHECK(tool.radius() == Catch::Approx(12.0));
  // Map MUST remain untouched during drag until LMB release
  CHECK(brushNode->brush().faceCount() == initialFaces);
  CHECK(patchNode->patch().pointColumnCount() == initialCols);

  SECTION("cancelling drag leaves map untouched and preserves preset")
  {
    const bool hadUndoBefore = map.canUndoCommand();
    tracker->cancel();
    CHECK_FALSE(tool.dragging());
    CHECK_FALSE(tool.hasPreview());
    CHECK(tool.segments() == 3);
    CHECK(tool.radius() == Catch::Approx(12.0));
    CHECK(map.canUndoCommand() == hadUndoBefore);
    CHECK(brushNode->brush().faceCount() == initialFaces);
    CHECK(patchNode->patch().pointColumnCount() == initialCols);
  }

  SECTION("releasing LMB commits bevels on both brush and patch in 1 undo step")
  {
    tracker->end(medPull);
    CHECK_FALSE(tool.dragging());
    CHECK_FALSE(tool.hasPreview());
    CHECK(tool.segments() == 3);
    CHECK(tool.radius() == Catch::Approx(12.0));
    CHECK(brushNode->brush().faceCount() > initialFaces);
    CHECK(patchNode->patch().pointColumnCount() > initialCols);

    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(brushNode->brush().faceCount() == initialFaces);
    CHECK(patchNode->patch().pointColumnCount() == initialCols);
  }
}

TEST_CASE("GeometryTools.BevelToolShiftClick2DPickAndBevelAll")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  map.grid().setSize(3); // 8-unit grid
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* cubeNode = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {cubeNode}}});
  mdl::selectNodes(map, {cubeNode});

  BevelTool tool{document};
  BevelToolController controller{tool};
  REQUIRE(tool.activate());

  SECTION("Shift+click consumes click even at radius 0 and applies preloaded bevel in 1 undo step")
  {
    // Default bevel preset is 1 face at 8u
    CHECK(tool.segments() == 1);
    CHECK(tool.radius() == Catch::Approx(8.0));

    const vm::segment3d edge{{64, 0, 64}, {64, 64, 64}};

    InputState shiftClick{100.0f, 100.0f};
    shiftClick.mouseDown(MouseButtons::Left);
    shiftClick.setModifierKeys(ModifierKeys::Shift);
    mdl::PickResult pr;
    pr.addHit(mdl::Hit{
      BevelTool::BrushEdgeHitType, 10.0, vm::vec3d{64, 32, 64}, BevelBrushEdge{cubeNode, edge}});
    shiftClick.setPickResult(std::move(pr));

    // At radius 0, click is still consumed (preventing SelectionTool face conversion)
    tool.setRadius(0.0);
    CHECK(controller.mouseClick(shiftClick));
    CHECK(cubeNode->brush().faceCount() == 6u);

    // Empty-space Shift+click is also consumed
    InputState emptyShiftClick{20.0f, 20.0f};
    emptyShiftClick.mouseDown(MouseButtons::Left);
    emptyShiftClick.setModifierKeys(ModifierKeys::Shift);
    CHECK(controller.mouseClick(emptyShiftClick));

    tool.setSegments(2);
    tool.setRadius(8.0);
    tool.setSnapToGrid(false);

    CHECK(controller.mouseClick(shiftClick));
    CHECK(cubeNode->brush().faceCount() == 8u);
    CHECK(tool.segments() == 2);
    CHECK(tool.radius() == Catch::Approx(8.0));

    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(cubeNode->brush().faceCount() == 6u);
  }

  SECTION("2D top view picks end-on vertical edge and drags on cross-section plane")
  {
    const gl::OrthographicCamera topCam{
      1.0f,
      8000.0f,
      gl::Camera::Viewport{0, 0, 800, 600},
      vm::vec3f{32.0f, 32.0f, 512.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};

    auto makeOrthoInput = [&](const vm::vec3d& worldPt) {
      const auto winPt = topCam.project(vm::vec3f{worldPt});
      const float topDownY = static_cast<float>(topCam.viewport().height) - winPt.y();
      const vm::ray3d ray{topCam.pickRay(winPt.x(), topDownY)};
      InputState st{winPt.x(), topDownY};
      st.setPickRequest(PickRequest{ray, topCam});
      return st;
    };

    InputState cornerInput = makeOrthoInput({64.0, 64.0, 32.0});
    const auto hit = tool.pickEdge(cornerInput.pickRay(), topCam, 4.0);
    REQUIRE(hit.has_value());
    REQUIRE(hit->hasType(BevelTool::BrushEdgeHitType));
    const auto& pickedEdge = hit->target<BevelBrushEdge>();
    CHECK(std::abs(pickedEdge.segment.start().x() - 64.0) < 0.1);
    CHECK(std::abs(pickedEdge.segment.end().x() - 64.0) < 0.1);
    CHECK(std::abs(pickedEdge.segment.start().y() - 64.0) < 0.1);
    CHECK(std::abs(pickedEdge.segment.end().y() - 64.0) < 0.1);
    CHECK(std::abs(pickedEdge.segment.end().z() - pickedEdge.segment.start().z()) > 60.0);

    cornerInput.mouseDown(MouseButtons::Left);
    mdl::PickResult pr;
    pr.addHit(*hit);
    cornerInput.setPickResult(std::move(pr));

    auto tracker = controller.acceptMouseDrag(cornerInput);
    REQUIRE(tracker != nullptr);

    // Pull diagonally inward by (8, 8) -> cross-section setback radius = 16 u
    InputState pullInput = makeOrthoInput({56.0, 56.0, 32.0});
    pullInput.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(pullInput));
    CHECK(tool.dragRadius() == Catch::Approx(16.0));
    tracker->cancel();
  }

  SECTION("bevelAllEdges bevels, reduces, and skips selected brushes in one undo step")
  {
    auto* thinNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{128, 0, 0}, {192, 64, 6}}, "stone") | kdl::value()};
    auto* waferNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{256, 0, 0}, {320, 64, 1}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {thinNode, waferNode}}});
    mdl::selectNodes(map, {thinNode, waferNode});

    tool.setSegments(4);
    tool.setRadius(8.0);
    tool.setSnapToGrid(false);

    REQUIRE(tool.bevelAllEdges());
    const auto& summary = tool.lastBevelAllSummary();
    CHECK(summary.brushCount == 3u);
    CHECK(summary.beveledCount == 2u);
    CHECK(summary.clampedCount == 1u);
    CHECK(summary.skippedCount == 1u);
    CHECK(cubeNode->brush().faceCount() > 6u);
    CHECK(thinNode->brush().faceCount() > 6u);
    CHECK(waferNode->brush().faceCount() == 6u);

    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(cubeNode->brush().faceCount() == 6u);
    CHECK(thinNode->brush().faceCount() == 6u);
    CHECK(waferNode->brush().faceCount() == 6u);
  }

  SECTION("bevelAllEdges runs in parallel batches with ScopedBusy for large selections")
  {
    std::vector<mdl::Node*> added;
    added.reserve(20u);
    for (int i = 0; i < 18; ++i)
    {
      const double x = static_cast<double>((i + 2) * 128);
      added.push_back(new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{x, 0, 0}, {x + 64, 64, 64}}, "stone")
        | kdl::value()});
    }
    auto* thinNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{128, 128, 0}, {192, 192, 6}}, "stone")
      | kdl::value()};
    auto* waferNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{256, 128, 0}, {320, 192, 1}}, "stone")
      | kdl::value()};
    added.push_back(thinNode);
    added.push_back(waferNode);

    mdl::addNodes(map, {{&mdl::parentForNodes(map), added}});
    mdl::selectNodes(map, added);

    std::vector<bool> busyEvents;
    auto busyConn = NotifierConnection{};
    busyConn += document.busyStateDidChangeNotifier.connect(
      [&](const bool busy) { busyEvents.push_back(busy); });

    tool.setSegments(4);
    tool.setRadius(8.0);
    tool.setSnapToGrid(false);

    REQUIRE(tool.bevelAllEdges());
    CHECK(busyEvents == std::vector<bool>{true, false});

    const auto& summary = tool.lastBevelAllSummary();
    CHECK(summary.brushCount == 21u);
    CHECK(summary.beveledCount == 20u);
    CHECK(summary.clampedCount == 1u);
    CHECK(summary.skippedCount == 1u);
    CHECK(thinNode->brush().faceCount() > 6u);
    CHECK(waferNode->brush().faceCount() == 6u);

    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(cubeNode->brush().faceCount() == 6u);
    CHECK(thinNode->brush().faceCount() == 6u);
  }
}

TEST_CASE("GeometryTools.BevelToolLifecycleSnapAndPreviewFixes")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  map.grid().setSize(4); // 16-unit grid
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  BevelTool tool{document};
  BevelToolController controller{tool};
  REQUIRE(tool.activate());

  SECTION("failed preview sets previewFailed and releasing writes no undo step")
  {
    auto* cubeNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {cubeNode}}});
    mdl::selectNodes(map, {cubeNode});

    const vm::segment3d edge{{64, 0, 64}, {64, 64, 64}};
    tool.selectEdge(cubeNode, edge, false);
    tool.beginDrag(1, 0.0);
    // A setback of 256 on a 64-unit cube cuts the whole brush away (96 still leaves a
    // wedge); the preview must fail cleanly with no undo step
    tool.updateDrag(2, 256.0);
    CHECK_FALSE(tool.hasPreview());
    CHECK(tool.previewFailed());
    CHECK_FALSE(tool.hideOriginalSelectionForPreview());

    const size_t modCountBefore = map.modificationCount();
    const std::string undoNameBefore =
      map.undoCommandName() ? *map.undoCommandName() : std::string{};
    CHECK_FALSE(tool.endDrag());
    CHECK_FALSE(tool.dragging());
    CHECK_FALSE(tool.previewFailed());
    CHECK(map.modificationCount() == modCountBefore);
    CHECK((map.undoCommandName() ? *map.undoCommandName() : std::string{}) == undoNameBefore);
    CHECK(cubeNode->brush().faceCount() == 6u);
  }

  SECTION("grid-snapped drag reports actual built steps and skips redundant preview rebuilds")
  {
    auto* bigCube = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {bigCube}}});
    mdl::selectNodes(map, {bigCube});

    const vm::segment3d edge{{128, 0, 128}, {128, 128, 128}};
    tool.selectEdge(bigCube, edge, false);
    tool.setSnapToGrid(true);

    tool.beginDrag(1, 0.0);
    // 2 grid cells (32 u) with 2 requested steps builds a 1-facet snapped chamfer of 32 u
    tool.updateDrag(2, 32.0);
    CHECK(tool.hasPreview());
    CHECK_FALSE(tool.previewFailed());
    CHECK(tool.previewSegments() == 1);
    CHECK(tool.previewRadius() == Catch::Approx(32.0));

    const size_t revAfterFirst = tool.previewRevision();
    tool.updateDrag(2, 32.0);
    tool.updateDrag(2, 31.6); // snaps to the same 32 u radius
    CHECK(tool.previewRevision() == revAfterFirst);

    // 3 grid cells (48 u) with 2 requested steps builds 2 snapped facets
    tool.updateDrag(2, 48.0);
    CHECK(tool.previewRevision() == revAfterFirst + 1u);
    CHECK(tool.previewSegments() == 2);
    CHECK(tool.previewRadius() == Catch::Approx(48.0));

    // N3 wheel monotonicity: at 8 grid cells (64 u on 8-unit grid), asking more steps
    // never drops the reported facet count in the cursor box (3 -> 3, 4 -> 3, 6 -> 4)
    map.grid().setSize(3); // 8-unit grid
    int prevShown = 0;
    for (int reqSteps = 1; reqSteps <= 6; ++reqSteps)
    {
      tool.updateDrag(reqSteps, 64.0);
      CHECK(tool.hasPreview());
      CHECK(tool.previewSegments() >= prevShown);
      prevShown = tool.previewSegments();
    }
    CHECK(tool.previewSegments() == 4);

    tool.cancelDrag();
  }

  SECTION("removing an ancestor group mid-drag cancels drag and guards tracker callbacks")
  {
    auto* cubeNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {cubeNode}}});
    mdl::selectNodes(map, {cubeNode});

    auto* groupNode = mdl::groupSelectedNodes(map, "BevelGroup");
    REQUIRE(groupNode != nullptr);
    mdl::openGroup(map, *groupNode);
    mdl::selectNodes(map, {cubeNode});

    const vm::segment3d edge{{64, 0, 64}, {64, 64, 64}};
    const gl::PerspectiveCamera cam{
      90.0f,
      1.0f,
      8000.0f,
      gl::Camera::Viewport{0, 0, 800, 600},
      vm::vec3f{128.0f, 32.0f, 160.0f},
      vm::normalize(vm::vec3f{-80.0f, 0.0f, -96.0f}),
      vm::vec3f{0.0f, 0.0f, 1.0f}};

    auto makeCamInput = [&](const vm::vec3d& worldPt) {
      const auto winPt = cam.project(vm::vec3f{worldPt});
      const float topDownY = static_cast<float>(cam.viewport().height) - winPt.y();
      const vm::ray3d ray{cam.pickRay(winPt.x(), topDownY)};
      InputState st{winPt.x(), topDownY};
      st.setPickRequest(PickRequest{ray, cam});
      return st;
    };

    InputState downState = makeCamInput({64.0, 32.0, 64.0});
    downState.mouseDown(MouseButtons::Left);
    mdl::PickResult bevPick;
    bevPick.addHit(mdl::Hit{
      BevelTool::BrushEdgeHitType, 10.0, vm::vec3d{64, 32, 64}, BevelBrushEdge{cubeNode, edge}});
    downState.setPickResult(std::move(bevPick));

    auto tracker = controller.acceptMouseDrag(downState);
    REQUIRE(tracker != nullptr);
    InputState pullState = makeCamInput({48.0, 32.0, 64.0});
    pullState.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(pullState));
    REQUIRE(tool.dragging());
    REQUIRE(tool.hasPreview());

    // Controller skips edge picking while a bevel drag is running
    mdl::PickResult dragPick;
    controller.pick(downState, dragPick);
    CHECK(dragPick.empty());

    // Removing the ancestor group fires nodesWillBeRemoved with only groupNode
    mdl::removeNodes(map, {groupNode});
    CHECK_FALSE(tool.dragging());
    CHECK_FALSE(tool.hasSelectedEdges());
    CHECK_FALSE(tool.hasPreview());

    // Subsequent callbacks on the cancelled tracker and tool must safely no-op
    CHECK_FALSE(tracker->update(pullState));
    InputState wheelUp = pullState;
    wheelUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
    tracker->mouseScroll(wheelUp);
    tracker->end(pullState);
    tool.updateDrag(2, 16.0);
    CHECK_FALSE(tool.dragging());
    CHECK_FALSE(tool.hasPreview());
  }

  SECTION("nodesDidChange prunes stale edges, clears stale preview, and cancels active drag")
  {
    auto* cubeNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {cubeNode}}});
    mdl::selectNodes(map, {cubeNode});

    const vm::segment3d edge{{64, 0, 64}, {64, 64, 64}};
    tool.selectEdge(cubeNode, edge, false);
    tool.setRadius(16.0);
    tool.updatePreview();
    REQUIRE(tool.hasPreview());
    REQUIRE(tool.hideOriginalSelectionForPreview());

    REQUIRE(mdl::translateSelection(map, vm::vec3d{32, 0, 0}));
    CHECK_FALSE(tool.hasSelectedEdges());
    CHECK_FALSE(tool.hasPreview());
    CHECK_FALSE(tool.hideOriginalSelectionForPreview());

    // Moving/undoing a brush while a drag is active cancels the drag and prunes stale edges
    const vm::segment3d movedEdge{{96, 0, 64}, {96, 64, 64}};
    tool.selectEdge(cubeNode, movedEdge, false);
    tool.beginDrag(1, 0.0);
    tool.updateDrag(1, 16.0);
    REQUIRE(tool.dragging());
    REQUIRE(tool.hasPreview());

    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK_FALSE(tool.dragging());
    CHECK_FALSE(tool.hasPreview());
    CHECK_FALSE(tool.hasSelectedEdges());
  }

  SECTION("hideOriginalSelectionForPreview stays false when groups are also selected")
  {
    auto* cubeNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    auto* groupedBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{128, 0, 0}, {192, 64, 64}}, "stone")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {cubeNode, groupedBrush}}});
    mdl::selectNodes(map, {groupedBrush});
    auto* groupNode = mdl::groupSelectedNodes(map, "PeerGroup");
    REQUIRE(groupNode != nullptr);

    mdl::deselectAll(map);
    mdl::selectNodes(map, {cubeNode});
    const vm::segment3d edge{{64, 0, 64}, {64, 64, 64}};
    tool.selectEdge(cubeNode, edge, false);
    tool.setRadius(16.0);
    tool.updatePreview();
    REQUIRE(tool.hasPreview());
    CHECK(tool.hideOriginalSelectionForPreview());

    // Adding a GroupNode to the selection must prevent hiding selection during preview
    mdl::selectNodes(map, {groupNode});
    tool.selectEdge(cubeNode, edge, false);
    tool.updatePreview();
    REQUIRE(tool.hasPreview());
    CHECK_FALSE(tool.hideOriginalSelectionForPreview());
  }

  SECTION("downward wheel scroll immediately steps down from grid-capped previewSegments")
  {
    map.grid().setSize(3); // 8-unit grid
    auto* bigCube = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {bigCube}}});
    mdl::selectNodes(map, {bigCube});

    const vm::segment3d edge{{128, 0, 128}, {128, 128, 128}};
    tool.setSnapToGrid(true);

    const gl::PerspectiveCamera cam{
      90.0f,
      1.0f,
      8000.0f,
      gl::Camera::Viewport{0, 0, 800, 600},
      vm::vec3f{192.0f, 64.0f, 256.0f},
      vm::normalize(vm::vec3f{-128.0f, 0.0f, -128.0f}),
      vm::vec3f{0.0f, 0.0f, 1.0f}};

    auto makeCamInput = [&](const vm::vec3d& worldPt) {
      const auto winPt = cam.project(vm::vec3f{worldPt});
      const float topDownY = static_cast<float>(cam.viewport().height) - winPt.y();
      const vm::ray3d ray{cam.pickRay(winPt.x(), topDownY)};
      InputState st{winPt.x(), topDownY};
      st.setPickRequest(PickRequest{ray, cam});
      return st;
    };

    InputState downState = makeCamInput({128.0, 64.0, 128.0});
    downState.mouseDown(MouseButtons::Left);
    mdl::PickResult pr;
    pr.addHit(mdl::Hit{
      BevelTool::BrushEdgeHitType, 10.0, vm::vec3d{128, 64, 128}, BevelBrushEdge{bigCube, edge}});
    downState.setPickResult(std::move(pr));

    auto tracker = controller.acceptMouseDrag(downState);
    REQUIRE(tracker != nullptr);

    // Pull 64 u (8 grid cells): autoSteps = 6, but grid snapping builds 4 facets
    InputState pull64 = makeCamInput({64.0, 64.0, 128.0});
    pull64.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(pull64));
    REQUIRE(tool.hasPreview());
    CHECK(tool.dragRadius() == Catch::Approx(64.0));
    CHECK(tool.dragSegments() == 6);
    CHECK(tool.previewSegments() == 4);

    // Wind wheel up several notches past the grid cap
    InputState wheelUp = pull64;
    wheelUp.scroll(ScrollSource::Mouse, 0.0f, 12.0f, 3.0f);
    tracker->mouseScroll(wheelUp);
    const auto builtAfterWheelUp = tool.previewSegments();
    CHECK(builtAfterWheelUp >= 4);

    // A single downward notch must take effect at once, counted from what was actually
    // built, however far the wheel was wound up before. With grid snapping the facets
    // built for the new request can be fewer still, never more.
    InputState wheelDown = pull64;
    wheelDown.scroll(ScrollSource::Mouse, 0.0f, -3.0f, 3.0f);
    tracker->mouseScroll(wheelDown);
    CHECK(tool.dragSegments() == builtAfterWheelUp - 1);
    CHECK(tool.previewSegments() < builtAfterWheelUp);
    CHECK(tool.previewSegments() >= 1);

    tracker->cancel();
  }

  SECTION("BevelTool preview resolves materials on newly cut brush facets and beveled patches")
  {
    auto materials = std::vector<gl::Material>{};
    materials.emplace_back("stone", gl::createTextureResource(gl::Texture{4, 4}));
    materials.emplace_back("patch_mat", gl::createTextureResource(gl::Texture{4, 4}));
    auto collections = std::vector<gl::MaterialCollection>{};
    collections.emplace_back(std::move(materials));
    map.materialManager().setMaterialCollections(std::move(collections));

    const auto* stoneMat = map.materialManager().material("stone");
    const auto* patchMat = map.materialManager().material("patch_mat");
    REQUIRE(stoneMat != nullptr);
    REQUIRE(patchMat != nullptr);

    auto* cubeNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    auto* patchNode = makeFlatPatchNode({128, 0, 0}, 64.0, 64.0);
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {cubeNode, patchNode}}});
    mdl::selectNodes(map, {cubeNode, patchNode});

    REQUIRE(stoneMat->usageCount() == 6u);
    REQUIRE(patchMat->usageCount() == 1u);

    const vm::segment3d edge{{64, 0, 64}, {64, 64, 64}};
    tool.selectEdge(cubeNode, edge, false);
    tool.selectPatchEdge(patchNode, mdl::PatchEdgeSide::Right, true);
    tool.setSegments(1);
    tool.setRadius(16.0);
    tool.updatePreview();
    REQUIRE(tool.hasPreview());

    // 6 original faces + 7 preview faces (6 original + 1 newly cut bevel facet) = 13
    CHECK(stoneMat->usageCount() == 13u);
    // 1 original patch + 1 beveled preview patch = 2
    CHECK(patchMat->usageCount() == 2u);

    tool.clearPreview();
    CHECK(stoneMat->usageCount() == 6u);
    CHECK(patchMat->usageCount() == 1u);
  }

  SECTION("changing grid size mid-drag updates BevelTool snapped preview immediately")
  {
    map.grid().setSize(4); // 16-unit grid
    auto* bigCube = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {bigCube}}});
    mdl::selectNodes(map, {bigCube});

    const vm::segment3d edge{{128, 0, 128}, {128, 128, 128}};
    tool.selectEdge(bigCube, edge, false);
    tool.setSnapToGrid(true);
    tool.beginDrag(1, 0.0);
    tool.updateDrag(2, 32.0);
    REQUIRE(tool.hasPreview());
    CHECK(tool.previewSegments() == 1);
    const size_t revBeforeGridChange = tool.previewRevision();

    // Halving grid to 8 u mid-drag without moving mouse must rebuild preview immediately
    map.grid().setSize(3);
    CHECK(tool.previewRevision() == revBeforeGridChange + 1u);
    CHECK(tool.previewSegments() == 2);

    tool.cancelDrag();
  }
}

TEST_CASE("GeometryTools.TwistToolBrushesAndPatches")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* brushNode = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-32, -32, 0}, {32, 32, 128}}, "stone")
    | kdl::value()};
  auto* patchNode = makeFlatPatchNode({96, -32, 0}, 64.0, 64.0);
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode, patchNode}}});
  mdl::selectNodes(map, {brushNode, patchNode});

  TwistTool tool{document};
  REQUIRE(tool.activate());
  tool.setSlices(4);
  tool.beginTwistDrag();
  tool.applyTwistDrag(2u, vm::Cd::half_pi());

  CHECK(tool.hasPreview());
  // Map untouched during drag
  CHECK(map.worldNode().defaultLayer()->childCount() == 2u);

  REQUIRE(tool.commitTwist());
  CHECK_FALSE(tool.hasPreview());
  // 1 brush split into 4 slabs + 1 patch = 5 children
  CHECK(map.worldNode().defaultLayer()->childCount() == 5u);

  REQUIRE(map.canUndoCommand());
  map.undoCommand();
  CHECK(map.worldNode().defaultLayer()->childCount() == 2u);

  SECTION("corner + face anchors spawn centered orthogonal ring and backward drag gives signed negative angle")
  {
    tool.reset();
    const auto& anchors = tool.anchors();
    CHECK(std::ranges::any_of(anchors, [](const auto& a) {
      return a.kind == TwistAnchorKind::Corner;
    }));
    const auto faceIt = std::ranges::find_if(anchors, [](const auto& a) {
      return a.kind == TwistAnchorKind::Face && a.axis.z() > 0.9;
    });
    REQUIRE(faceIt != anchors.end());

    tool.selectAnchor(*faceIt);
    REQUIRE(tool.selectedAnchor().has_value());
    CHECK(tool.axisDir().z() > 0.9);
    CHECK(tool.ringRadius() >= tool.footprintRadius());
    CHECK(tool.widgetCenter().z() == vm::approx{faceIt->position.z() + 0.5});

    // Place camera above +Z looking straight down at widgetCenter; click ring at +X and drag 5 deg CW
    const gl::PerspectiveCamera topCam{
      90.0f,
      1.0f,
      8000.0f,
      gl::Camera::Viewport{0, 0, 1000, 1000},
      vm::vec3f{vm::vec3d{faceIt->position.x(), faceIt->position.y(), faceIt->position.z() + 400.0}},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};

    const double r = tool.ringRadius();
    const vm::vec3d ringStartPt = tool.widgetCenter() + vm::vec3d{r, 0.0, 0.0};
    const double cwRad = -vm::to_radians(5.0);
    const vm::vec3d ringEndPt =
      tool.widgetCenter() + vm::vec3d{r * std::cos(cwRad), r * std::sin(cwRad), 0.0};

    auto makeCamInput = [&](const vm::vec3d& worldPt) {
      const auto winPt = topCam.project(vm::vec3f{worldPt});
      const float topDownY =
        static_cast<float>(topCam.viewport().height) - winPt.y();
      const vm::ray3d ray{topCam.pickRay(winPt.x(), topDownY)};
      InputState st{winPt.x(), topDownY};
      st.setPickRequest(PickRequest{ray, topCam});
      return st;
    };

    tool.setSnapToGrid(false);
    InputState startInput = makeCamInput(ringStartPt);
    startInput.mouseDown(MouseButtons::Left);
    mdl::PickResult pr;
    TwistToolController3D controller{tool};
    ToolController& tc = controller;
    tc.pick(startInput, pr);
    startInput.setPickResult(std::move(pr));

    auto tracker = tc.acceptMouseDrag(startInput);
    REQUIRE(tracker != nullptr);
    InputState endInput = makeCamInput(ringEndPt);
    endInput.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(endInput));
    CHECK(vm::to_degrees(tool.angle()) < 0.0);
    CHECK(vm::to_degrees(tool.angle()) > -20.0);
    tracker->cancel();
  }

  SECTION("direct click-and-hold drag on vertex anchor twists immediately without ring click")
  {
    tool.reset();
    tool.setSnapToGrid(false);
    REQUIRE_FALSE(tool.selectedAnchor().has_value());

    const auto& anchors = tool.anchors();
    const auto faceIt = std::ranges::find_if(anchors, [](const auto& a) {
      return a.kind == TwistAnchorKind::Face && a.axis.z() > 0.9;
    });
    REQUIRE(faceIt != anchors.end());

    // Side-elevated perspective camera looking from -Y toward the top face center
    const gl::PerspectiveCamera sideCam{
      90.0f,
      1.0f,
      8000.0f,
      gl::Camera::Viewport{0, 0, 1000, 1000},
      vm::vec3f{vm::vec3d{faceIt->position.x(), faceIt->position.y() - 300.0, faceIt->position.z() + 120.0}},
      vm::normalize(vm::vec3f{0.0f, 300.0f, -120.0f}),
      vm::normalize(vm::vec3f{0.0f, 120.0f, 300.0f})};

    const auto winPt = sideCam.project(vm::vec3f{faceIt->position});
    const float topDownY = static_cast<float>(sideCam.viewport().height) - winPt.y();
    const vm::ray3d ray{sideCam.pickRay(winPt.x(), topDownY)};

    InputState startInput{winPt.x(), topDownY};
    startInput.setPickRequest(PickRequest{ray, sideCam});
    startInput.mouseDown(MouseButtons::Left);

    mdl::PickResult pr;
    TwistToolController3D controller{tool};
    ToolController& tc = controller;
    tc.pick(startInput, pr);
    REQUIRE(pr.first(mdl::HitFilters::type(TwistTool::AnchorHitType)).isMatch());
    startInput.setPickResult(std::move(pr));

    auto tracker = tc.acceptMouseDrag(startInput);
    REQUIRE(tracker != nullptr);
    CHECK(tool.dragging());
    CHECK(tool.selectedAnchor().has_value());

    // Drag right -> positive twist angle
    InputState dragRight{winPt.x() + 120.0f, topDownY};
    dragRight.setPickRequest(PickRequest{ray, sideCam});
    dragRight.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(dragRight));
    CHECK(tool.hasPreview());
    CHECK(vm::to_degrees(tool.angle()) > 45.0);

    // Drag left past origin -> negative twist angle
    InputState dragLeft{winPt.x() - 120.0f, topDownY};
    dragLeft.setPickRequest(PickRequest{ray, sideCam});
    dragLeft.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(dragLeft));
    CHECK(vm::to_degrees(tool.angle()) < -45.0);

    // Cancel reverts preview and clears anchor cleanly
    tracker->cancel();
    CHECK_FALSE(tool.dragging());
    CHECK_FALSE(tool.hasPreview());
    CHECK_FALSE(tool.selectedAnchor().has_value());

    // Second direct drag commits cleanly on release
    auto tracker2 = tc.acceptMouseDrag(startInput);
    REQUIRE(tracker2 != nullptr);
    REQUIRE(tracker2->update(dragRight));
    tracker2->end(dragRight);
    CHECK_FALSE(tool.dragging());
    CHECK_FALSE(tool.hasPreview());
    CHECK_FALSE(tool.selectedAnchor().has_value());
    CHECK(map.worldNode().defaultLayer()->childCount() == 5u);
  }
}

TEST_CASE("GeometryTools.BendToolCantileverMultiBrushAndPatch")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* bNearAnchor = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, -32, 0}, {64, 32, 64}}, "stone") | kdl::value()};
  auto* bNearFace = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{128, -32, 0}, {192, 32, 64}}, "stone")
    | kdl::value()};
  auto* patchNode = makeFlatPatchNode({64, -32, 0}, 64.0, 64.0);
  mdl::addNodes(
    map, {{&mdl::parentForNodes(map), {bNearAnchor, bNearFace, patchNode}}});
  mdl::selectNodes(map, {bNearAnchor, bNearFace, patchNode});

  const vm::vec3d anchorCenterBefore = bNearAnchor->logicalBounds().center();
  const vm::vec3d faceCenterBefore = bNearFace->logicalBounds().center();

  BendTool tool{document};
  REQUIRE(tool.activate());
  REQUIRE(tool.beginBend(vm::vec3d{192, 0, 32}, vm::vec3d{1, 0, 0}));
  tool.updateBend(vm::vec3d{192, 0, 96});
  CHECK(tool.hasPreview());
  // Map untouched before release
  CHECK(bNearFace->logicalBounds().center() == faceCenterBefore);

  REQUIRE(tool.commitBend());
  const double dispAnchor =
    vm::length(bNearAnchor->logicalBounds().center() - anchorCenterBefore);
  const double dispFace =
    vm::length(bNearFace->logicalBounds().center() - faceCenterBefore);
  CHECK(dispFace > dispAnchor * 2.5);
  CHECK(patchNode->logicalBounds().max.z() > 1.0);
}

TEST_CASE("GeometryTools.ClipToolDeferredSubtractAndDirectVolumeManipulation")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* wall = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone")
    | kdl::value()};
  auto* patchNode = makeFlatPatchNode({0, 0, 64}, 128.0, 128.0);
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {wall, patchNode}}});
  mdl::selectNodes(map, {wall, patchNode});

  ClipTool tool{document};
  REQUIRE(tool.activate());
  REQUIRE(tool.setVolumeFromBounds(vm::bbox3d{{32, 32, 32}, {96, 96, 96}}));
  CHECK(tool.hasVolume());

  // Manipulate volume face, vertex, and translate on grid without mutating map
  mdl::Brush base = *tool.volumeBrush();
  const size_t topFaceIdx = *base.findFace(vm::vec3d{0, 0, 1});
  REQUIRE(tool.extrudeVolumeFace(topFaceIdx, vm::vec3d{0, 0, 16}, base));
  CHECK(tool.volumeBrush()->bounds().max.z() == vm::approx{112.0});
  REQUIRE(tool.moveVolume(vm::vec3d{0, 0, 0}));
  // Map must STILL have only the 2 original children until Enter/performSubtract!
  CHECK(map.worldNode().defaultLayer()->childCount() == 2u);

  SECTION("Esc cancels volume without touching map")
  {
    CHECK(tool.cancel());
    CHECK_FALSE(tool.hasVolume());
    CHECK(map.worldNode().defaultLayer()->childCount() == 2u);
  }

  SECTION("performSubtract CSG subtracts wall into hollow pieces and insets patch")
  {
    REQUIRE(tool.performSubtract());
    CHECK_FALSE(tool.hasVolume());
    CHECK(map.worldNode().defaultLayer()->childCount() > 2u);
    CHECK(patchNode->patch().bounds().min.z() == vm::approx{32.0});

    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(map.worldNode().defaultLayer()->childCount() == 2u);
    CHECK(patchNode->patch().bounds().min.z() == vm::approx{64.0});
  }
}

TEST_CASE("GeometryTools.ModalExtrudePatchExtrudeShearAndSweepPatches")
{
  auto logger = TestLogger{};
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  document.setTargetLogger(&logger);
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  SECTION("Modal disconnected extrude pushes sloped face indefinitely without tapering")
  {
    mdl::Brush base =
      builder.createCuboid(vm::bbox3d{{0, -32, 0}, {64, 32, 64}}, "rock") | kdl::value();
    REQUIRE(base.clip(
                  map.worldBounds(),
                  mdl::BrushFace::createFromStandard(
                    {0, 0, 32},
                    {0, 32, 32},
                    {64, 0, 96},
                    "slope_mat",
                    {},
                    {},
                    mdl::MapFormat::Standard)
                    | kdl::value())
              .is_success());
    auto* sloped = new mdl::BrushNode{std::move(base)};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {sloped}}});
    mdl::selectNodes(map, {sloped});

    ExtrudeTool tool{document};
    tool.setModalDisconnectedMode(true);
    CHECK(tool.modalDisconnectedMode());

    const vm::ray3d pickRay{vm::vec3d{-16, 0, 80}, vm::vec3d{1, 0, -1}};
    auto pickResult = mdl::PickResult::byDistance();
    mdl::pick(map, pickRay, pickResult);
    const gl::PerspectiveCamera cam{
      90.0f,
      1.0f,
      8000.0f,
      gl::Camera::Viewport{0, 0, 1920, 1080},
      vm::vec3f{pickRay.origin},
      vm::vec3f{vm::normalize(pickRay.direction)},
      vm::vec3f{0, 0, 1}};
    const auto hit = tool.pick3D(pickRay, cam, pickResult);
    REQUIRE(hit.isMatch());
    pickResult.addHit(hit);
    tool.updateProposedDragHandles(pickResult);
    REQUIRE_FALSE(tool.proposedDragHandles().empty());

    auto dragState = ExtrudeDragState{
      tool.proposedDragHandles(),
      ExtrudeTool::getDragFaces(tool.proposedDragHandles()),
      false,
      vm::vec3d{0, 0, 0}};
    tool.beginStamp();
    REQUIRE(tool.stamp(vm::vec3d{0, 0, 256}, dragState));
    tool.commit(dragState);

    CHECK(map.selection().brushes.size() == 1u);
    CHECK(map.selection().brushes.front() != sloped);
    CHECK(map.selection().brushes.front()->brush().closed());
  }

  SECTION("ExtrudeTool expands patch outer edge along outward curve direction")
  {
    auto* patchNode = makeFlatPatchNode({0, 0, 0}, 64.0, 64.0);
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {patchNode}}});
    mdl::selectNodes(map, {patchNode});

    ExtrudeTool tool{document};
    const auto hitData = PatchExtrudeHitData{
      patchNode,
      mdl::PatchEdgeSide::Right,
      patchNode->patch(),
      vm::vec3d{1, 0, 0},
      {},
      vm::vec3d{64, 32, 0}};
    tool.beginPatchExtrude();
    REQUIRE(tool.patchExtrude(hitData, 32.0));
    tool.commitPatchExtrude(true);

    CHECK(patchNode->patch().pointColumnCount() == 5u);
    CHECK(patchNode->patch().bounds().max.x() == vm::approx{96.0});
  }

  SECTION("ShearTool safely shears zero-thickness flat patch without NaNs")
  {
    auto* patchNode = makeFlatPatchNode({0, 0, 0}, 64.0, 64.0);
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {patchNode}}});
    mdl::selectNodes(map, {patchNode});

    ShearTool tool{document};
    REQUIRE(tool.activate());
    const mdl::Hit hit{
      ShearTool::ShearToolSideHitType,
      10.0,
      vm::vec3d{64, 32, 0},
      BBoxSide{vm::vec3d{1, 0, 0}}};
    tool.startShearWithHit(hit);
    tool.shearByDelta(vm::vec3d{0, 0, 32});
    tool.commitShear();

    for (const auto& cp : patchNode->patch().controlPoints())
    {
      CHECK(std::isfinite(cp.x()));
      CHECK(std::isfinite(cp.y()));
      CHECK(std::isfinite(cp.z()));
    }
    CHECK(patchNode->patch().bounds().max.z() > 16.0);
  }

  SECTION("SweepTool cancels drag and prunes edges when source brush group is removed")
  {
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode}}});
    mdl::selectNodes(map, {brushNode});
    auto* groupNode = mdl::groupSelectedNodes(map, "SweepGroup");
    REQUIRE(groupNode != nullptr);
    mdl::openGroup(map, *groupNode);
    mdl::selectNodes(map, {brushNode});

    SweepTool tool{document};
    REQUIRE(tool.activate());
    const vm::segment3d edge{{0, 0, 64}, {64, 0, 64}};
    tool.selectEdge(brushNode, edge, false);
    const auto topFaceIdx = brushNode->brush().findFace(vm::vec3d{0, 0, 1});
    REQUIRE(topFaceIdx.has_value());
    tool.beginDrag(SweepBrushEdge{brushNode, edge}, *topFaceIdx);
    tool.updateDrag(32.0, 0.0, 0);
    REQUIRE(tool.dragging());
    REQUIRE(tool.hasPreview());

    // Simulate parent group removal mid-drag
    mdl::closeGroup(map);
    mdl::removeNodes(map, {groupNode});

    CHECK_FALSE(tool.dragging());
    CHECK_FALSE(tool.hasPreview());
    CHECK_FALSE(tool.hasSelectedEdges());
    CHECK_FALSE(tool.endDrag());
  }

  SECTION("Regression guards: Bevel empty/unselected edge, Bend invalid click, Shear flat axis, Inset closed group")
  {
    auto* b = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    auto* flatPatch = makeFlatPatchNode({128, 0, 0}, 64.0, 64.0);
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {b, flatPatch}}});
    mdl::selectNodes(map, {b, flatPatch});

    // BevelToolController ignores empty space and switches to newly dragged unselected edge
    BevelTool bev{document};
    BevelToolController bevCtrl{bev};
    REQUIRE(bev.activate());
    bev.selectEdge(b, vm::segment3d{{64, 0, 64}, {64, 64, 64}}, false);
    InputState emptyDrag{10.0f, 10.0f};
    emptyDrag.mouseDown(MouseButtons::Left);
    CHECK(bevCtrl.acceptMouseDrag(emptyDrag) == nullptr);

    // BendToolController refuses unbendable flat-axis start
    mdl::deselectAll(map);
    mdl::selectNodes(map, {flatPatch});
    BendTool bend{document};
    BendToolController bendCtrl{bend};
    REQUIRE(bend.activate());
    const gl::PerspectiveCamera cam{
      90.0f,
      1.0f,
      8000.0f,
      gl::Camera::Viewport{0, 0, 1000, 1000},
      vm::vec3f{160.0f, 32.0f, 200.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};
    InputState badBend{500.0f, 500.0f};
    badBend.setPickRequest(
      PickRequest{vm::ray3d{vm::vec3d{160, 32, 200}, vm::vec3d{0, 0, -1}}, cam});
    badBend.mouseDown(MouseButtons::Left);
    mdl::PickResult bendPr;
    bendPr.addHit(mdl::Hit{
      BendTool::FaceHandleHitType,
      1.0,
      vm::vec3d{160, 32, 0},
      BendHandleData{vm::vec3d{160, 32, 0}, vm::vec3d{0, 0, 1}, {}, nullptr, flatPatch}});
    badBend.setPickResult(std::move(bendPr));
    CHECK(bendCtrl.acceptMouseDrag(badBend) == nullptr);

    // ShearTool refuses picking flat-patch zero-thickness Z axis
    mdl::deselectAll(map);
    mdl::selectNodes(map, {flatPatch});
    ShearTool shear{document};
    REQUIRE(shear.activate());
    const mdl::Hit badShearHit{
      ShearTool::ShearToolSideHitType,
      10.0,
      vm::vec3d{160, 32, 0},
      BBoxSide{vm::vec3d{0, 0, 1}}};
    shear.startShearWithHit(badShearHit);
    shear.shearByDelta(vm::vec3d{16, 0, 0});
    CHECK(shear.bboxShearMatrix() == vm::mat4x4d::identity());
    shear.commitShear();

    // Unified ClipTool skips brushes inside closed groups when nothing is selected
    mdl::deselectAll(map);
    mdl::selectNodes(map, {b});
    auto* grp = mdl::groupSelectedNodes(map, "ClosedGrp");
    REQUIRE(grp != nullptr);
    mdl::deselectAll(map);

    ClipTool clipTool{document};
    REQUIRE(clipTool.activate());
    REQUIRE(clipTool.setVolumeFromBounds(vm::bbox3d{{-16, -16, -16}, {80, 80, 80}}));
    CHECK_FALSE(clipTool.performSubtract());
  }
}

TEST_CASE("GeometryTools.BevelTwistBendInsetPreviewRenderSafe")
{
  const auto resourcesDir = std::filesystem::path{__FILE__}
                              .parent_path()
                              .parent_path()
                              .parent_path()
                              .parent_path()
                              .parent_path()
                            / "app" / "TrenchBroom" / "resources";
  const auto fontPath = resourcesDir / "fonts" / "SourceSansPro-Regular.otf";
  const auto shaderDir = resourcesDir / "shader";
  REQUIRE(std::filesystem::exists(fontPath));
  REQUIRE(std::filesystem::exists(shaderDir));

  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* brushNode = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
  auto* peerBrushNode = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-128, 0, 0}, {-64, 64, 64}}, "stone") | kdl::value()};
  auto* patchNode = makeFlatPatchNode({128, 0, 0}, 64.0, 64.0);
  auto* peerPatchNode = makeFlatPatchNode({256, 0, 0}, 64.0, 64.0);
  mdl::addNodes(
    map,
    {{&mdl::parentForNodes(map), {brushNode, peerBrushNode, patchNode, peerPatchNode}}});
  mdl::selectNodes(map, {brushNode, peerBrushNode, patchNode, peerPatchNode});

  struct RenderTestGl final : public gl::TestGl
  {
    GLuint m_nextProgramId = 1u;
    GLuint m_nextShaderId = 1u;
    GLuint m_nextBufferId = 1u;
    GLuint m_nextTextureId = 1u;
    GLuint m_currentProgram = 0u;

    void getIntegerv(const GLenum pname, GLint* params) override
    {
      if (pname == GL_CURRENT_PROGRAM && params)
      {
        *params = static_cast<GLint>(m_currentProgram);
      }
    }

    GLuint createProgram() override { return m_nextProgramId++; }

    void getProgramiv(GLuint, const GLenum pname, GLint* params) override
    {
      if (params)
      {
        *params = (pname == GL_LINK_STATUS) ? 1 : 0;
      }
    }

    void useProgram(const GLuint program) override { m_currentProgram = program; }

    GLuint createShader(GLenum) override { return m_nextShaderId++; }

    void getShaderiv(GLuint, const GLenum pname, GLint* params) override
    {
      if (params)
      {
        *params = (pname == GL_COMPILE_STATUS) ? 1 : 0;
      }
    }

    GLint getAttribLocation(GLuint, const GLchar*) override { return 0; }

    GLint getUniformLocation(GLuint, const GLchar*) override { return 0; }

    void genBuffers(const GLsizei n, GLuint* buffers) override
    {
      for (GLsizei i = 0; i < n; ++i)
      {
        buffers[i] = m_nextBufferId++;
      }
    }

    void genTextures(const GLsizei n, GLuint* textures) override
    {
      for (GLsizei i = 0; i < n; ++i)
      {
        textures[i] = m_nextTextureId++;
      }
    }
  };

  RenderTestGl testGl;
  gl::ShaderManager shaderManager{[&](const auto& p) { return resourcesDir / p; }};
  for (const auto* shaderCfg : {
         &gl::Shaders::FaceShader,
         &gl::Shaders::PatchShader,
         &gl::Shaders::EdgeShader,
         &gl::Shaders::BrushFaceShader,
         &gl::Shaders::BrushEdgeShader,
         &gl::Shaders::VaryingPCShader,
         &gl::Shaders::VaryingPUniformCShader,
         &gl::Shaders::HandleShader,
         &gl::Shaders::ColoredHandleShader,
         &gl::Shaders::ColoredTextShader,
         &gl::Shaders::TextShader,
         &gl::Shaders::TextBackgroundShader,
         &gl::Shaders::TriangleShader,
       })
  {
    REQUIRE(shaderManager.loadProgram(testGl, *shaderCfg).is_success());
  }
  gl::FontManager fontManager{[&](const auto&) { return fontPath; }};
  gl::VboManager vboManager;
  struct GlCleanupGuard
  {
    gl::FontManager& fontMgr;
    gl::VboManager& vboMgr;
    gl::Gl& gl;
    ~GlCleanupGuard()
    {
      fontMgr.clearCache();
      fontMgr.destroyPendingFonts(gl);
      vboMgr.destroyPendingVbos(gl);
    }
  } glCleanupGuard{fontManager, vboManager, testGl};
  const gl::PerspectiveCamera cam{
    90.0f,
    1.0f,
    8000.0f,
    gl::Camera::Viewport{0, 0, 1000, 1000},
    vm::vec3f{32.0f, -200.0f, 32.0f},
    vm::vec3f{0.0f, 1.0f, 0.0f},
    vm::vec3f{0.0f, 0.0f, 1.0f}};

  auto renderToolBatch = [&](const auto& renderFn) {
    render::RenderContext ctx{
      testGl, render::RenderMode::Render3D, cam, fontManager, shaderManager};
    {
      render::RenderBatch batch{vboManager};
      renderFn(ctx, batch);
      batch.render(ctx);
    }
    vboManager.destroyPendingVbos(testGl);
  };

  SECTION("BevelTool preview with modified + unmodified peers survives RenderBatch::render")
  {
    BevelTool bevel{document};
    BevelToolController controller{bevel};
    REQUIRE(bevel.activate());

    const vm::segment3d edge{{64, 0, 64}, {64, 64, 64}};
    bevel.selectEdge(brushNode, edge, false);
    bevel.selectPatchEdge(patchNode, mdl::PatchEdgeSide::Right, true);

    // the free-hand drag measures on the brush, so both states need a pick ray
    auto makeCamInput = [&](const vm::vec3d& worldPt) {
      const auto winPt = cam.project(vm::vec3f{worldPt});
      const float topDownY = static_cast<float>(cam.viewport().height) - winPt.y();
      const vm::ray3d ray{cam.pickRay(winPt.x(), topDownY)};
      InputState st{winPt.x(), topDownY};
      st.setPickRequest(PickRequest{ray, cam});
      return st;
    };

    InputState downState = makeCamInput({64.0, 32.0, 64.0});
    downState.mouseDown(MouseButtons::Left);
    mdl::PickResult bevPick;
    bevPick.addHit(mdl::Hit{
      BevelTool::BrushEdgeHitType, 10.0, vm::vec3d{64, 32, 64}, BevelBrushEdge{brushNode, edge}});
    downState.setPickResult(std::move(bevPick));
    auto tracker = controller.acceptMouseDrag(downState);
    REQUIRE(tracker != nullptr);

    InputState dragState = makeCamInput({40.0, 32.0, 64.0});
    dragState.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(dragState));
    REQUIRE(bevel.hasPreview());
    REQUIRE(bevel.hideOriginalSelectionForPreview());

    renderToolBatch([&](render::RenderContext& ctx, render::RenderBatch& batch) {
      static_cast<ToolController&>(controller).render(dragState, ctx, batch);
    });

    tracker->cancel();
    CHECK_FALSE(bevel.hasPreview());
    bevel.deactivate();
  }

  SECTION("TwistTool, BendTool, and ClipTool previews survive RenderBatch::render and deactivate cleanly")
  {
    {
      TwistTool twist{document};
      REQUIRE(twist.activate());
      twist.setSlices(4);
      twist.beginTwistDrag();
      twist.applyTwistDrag(2u, vm::Cd::half_pi());
      REQUIRE(twist.hasPreview());
      renderToolBatch([&](render::RenderContext& ctx, render::RenderBatch& batch) {
        twist.render(ctx, batch, mdl::PickResult{});
      });
      twist.deactivate();
    }

    {
      BendTool bend{document};
      REQUIRE(bend.activate());
      REQUIRE(bend.beginBend(vm::vec3d{64, 32, 32}, vm::vec3d{1, 0, 0}));
      bend.updateBend(vm::vec3d{64, 32, 96});
      REQUIRE(bend.hasPreview());
      renderToolBatch([&](render::RenderContext& ctx, render::RenderBatch& batch) {
        bend.render(ctx, batch, mdl::PickResult{});
      });
      bend.deactivate();
    }

    {
      ClipTool clipTool{document};
      REQUIRE(clipTool.activate());
      REQUIRE(clipTool.setVolumeFromBounds(vm::bbox3d{{16, 16, 16}, {48, 48, 48}}));
      REQUIRE(clipTool.hasVolume());
      renderToolBatch([&](render::RenderContext& ctx, render::RenderBatch& batch) {
        clipTool.render(ctx, batch, mdl::PickResult{});
      });
      clipTool.clearVolume();

      // Multi-viewport Shift+hover Auto-Trim face highlight must not retain a VBO across deactivate
      clipTool.updateHoveredTrimFace(mdl::BrushFaceHandle{brushNode, 0u});
      renderToolBatch([&](render::RenderContext& ctx, render::RenderBatch& batch) {
        clipTool.render(ctx, batch, mdl::PickResult{}, std::nullopt, true);
      });
      renderToolBatch([&](render::RenderContext& ctx, render::RenderBatch& batch) {
        clipTool.render(ctx, batch, mdl::PickResult{}, std::nullopt, true);
      });
      clipTool.deactivate();
      CHECK(vboManager.currentVboCount() == 0u);
      CHECK_FALSE(vboManager.hasPendingDestroys());
    }

    {
      AssemblePatchTool patchTool{document};
      REQUIRE(patchTool.activate());
      patchTool.setShapeKind(PatchShapeKind::QuadSphere);
      patchTool.updateShapePreview(vm::bbox3d{{-64, -64, -64}, {64, 64, 64}});
      REQUIRE(patchTool.hasPreviewPatches());
      REQUIRE(patchTool.previewPatches().size() == 6u);
      renderToolBatch([&](render::RenderContext& ctx, render::RenderBatch& batch) {
        patchTool.render(ctx, batch);
      });
      patchTool.clearPreview();
      patchTool.deactivate();
    }
  }
}

TEST_CASE("GeometryTools.AssembleBrushToolUndoHistoryAndShiftExtrudeAutoCreate")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* floorBrush = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-128, -128, -16}, {128, 128, 0}}, "stone")
    | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {floorBrush}}});

  const vm::vec3f dir = vm::normalize(vm::vec3f{0.0f, 1.0f, -0.6f});
  const vm::vec3f right = vm::normalize(vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f}));
  const vm::vec3f up = vm::cross(right, dir);
  const gl::PerspectiveCamera cam{
    90.0f,
    1.0f,
    8000.0f,
    gl::Camera::Viewport{0, 0, 1000, 1000},
    vm::vec3f{0.0f, -200.0f, 160.0f},
    dir,
    up};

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
    st.setPickResult(std::move(pr));
    return st;
  };

  AssembleBrushTool tool{document};
  AssembleBrushToolController3D controller{tool};
  ToolController& tc = controller;
  REQUIRE(tool.activate());

  // Click 4 vertices on top face of floorBrush to draw a 2D polygon
  CHECK(tc.mouseClick(makeInput(vm::vec3d{-32, -32, 0})));
  CHECK(tc.mouseClick(makeInput(vm::vec3d{32, -32, 0})));
  CHECK(tc.mouseClick(makeInput(vm::vec3d{32, 32, 0})));
  CHECK(tc.mouseClick(makeInput(vm::vec3d{-32, 32, 0})));

  CHECK(tool.polyhedron().polygon());
  CHECK(tool.polyhedron().vertexCount() == 4u);
  CHECK(tool.canUndo());

  // Undo & redo drawn vertex history
  REQUIRE(tool.undo());
  CHECK(tool.polyhedron().vertexCount() == 3u);
  CHECK(tool.canRedo());
  REQUIRE(tool.redo());
  CHECK(tool.polyhedron().vertexCount() == 4u);

  SECTION("Zero-delta Shift-drag preserves 2D polygon without creating a brush")
  {
    auto shiftDown = makeInput(vm::vec3d{0, 0, 0}, MouseButtons::Left, ModifierKeys::Shift);
    auto tracker = tc.acceptMouseDrag(shiftDown);
    REQUIRE(tracker != nullptr);
    tracker->end(shiftDown);
    CHECK(tool.polyhedron().polygon());
    CHECK(map.worldNode().defaultLayer()->childCount() == 1u);
  }

  SECTION("Shift-drag extrudes 2D shape directly into a committed map brush without Enter")
  {
    auto shiftDown = makeInput(vm::vec3d{0, 0, 0}, MouseButtons::Left, ModifierKeys::Shift);
    auto tracker = tc.acceptMouseDrag(shiftDown);
    REQUIRE(tracker != nullptr);

    auto shiftUp = makeInput(vm::vec3d{0, 0, 64}, MouseButtons::Left, ModifierKeys::Shift);
    CHECK(tracker->update(shiftUp));
    CHECK(tool.hasBrushes());
    // Still in preview until mouse release
    CHECK(map.worldNode().defaultLayer()->childCount() == 1u);

    tracker->end(shiftUp);
    // Brush created immediately on release without Enter!
    CHECK(map.worldNode().defaultLayer()->childCount() == 2u);
    CHECK(tool.polyhedron().empty());
    CHECK_FALSE(tool.hasBrushes());
    CHECK_FALSE(tool.canUndo());

    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(map.worldNode().defaultLayer()->childCount() == 1u);
  }
}

TEST_CASE("GeometryTools.ClipToolPolygonVolumeAttentionLockAndUndo")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* wall = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone")
    | kdl::value()};
  auto* bystander = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{256, 0, 0}, {320, 64, 128}}, "stone")
    | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {wall, bystander}}});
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
    st.setPickResult(std::move(pr));
    return st;
  };

  ClipTool tool{document};
  ClipToolController3D controller{tool};
  ToolController& tc = controller;
  REQUIRE(tool.activate());

  // Step 1: Click 4 vertices to draw a 2D quad on top of wall (3-pt Clip -> 4-pt Polygon2D)
  CHECK(tc.mouseClick(makeInput(vm::vec3d{32, 32, 128})));
  CHECK(tc.mouseClick(makeInput(vm::vec3d{96, 32, 128})));
  CHECK(tc.mouseClick(makeInput(vm::vec3d{96, 96, 128})));
  CHECK(tc.mouseClick(makeInput(vm::vec3d{32, 96, 128})));

  CHECK(tool.hasPolygon());
  CHECK_FALSE(tool.hasVolume());
  CHECK(tool.pointCount() == 4u);
  REQUIRE(tool.undo());
  CHECK(tool.pointCount() == 3u);
  CHECK_FALSE(tool.hasPolygon());
  CHECK(tool.canClip());
  REQUIRE(tool.redo());
  CHECK(tool.hasPolygon());
  CHECK(tool.pointCount() == 4u);

  // Step 2: Shift+drag extrudes the 2D shape down into a 3D subtraction volume
  auto shiftDown =
    makeInput(vm::vec3d{64, 64, 128}, MouseButtons::Left, ModifierKeys::Shift);
  auto extrudeTracker = tc.acceptMouseDrag(shiftDown);
  REQUIRE(extrudeTracker != nullptr);
  auto shiftDrag =
    makeInput(vm::vec3d{64, 64, 64}, MouseButtons::Left, ModifierKeys::Shift);
  CHECK(extrudeTracker->update(shiftDrag));
  extrudeTracker->end(shiftDrag);

  REQUIRE(tool.hasVolume());
  CHECK_FALSE(tool.hasPolygon());
  CHECK(tool.volumeBrush()->bounds() == vm::bbox3d{{32, 32, 64}, {96, 96, 128}});
  // Nothing mutated in the map yet
  CHECK(map.worldNode().defaultLayer()->childCount() == 2u);

  // Step 3: Volume retains tool attention for drags and on-volume clicks, while off-volume clicks fall through
  CHECK(tc.acceptMouseDrag(makeInput(vm::vec3d{-300, -300, 128})) == nullptr);
  CHECK(tc.acceptMouseDrag(makeInput(vm::vec3d{288, 32, 128})) == nullptr);
  CHECK_FALSE(tc.mouseClick(makeInput(vm::vec3d{288, 32, 128})));
  CHECK(tool.volumeBrush()->bounds() == vm::bbox3d{{32, 32, 64}, {96, 96, 128}});

  auto volumeClick = makeInput(vm::vec3d{64, 64, 128});
  mdl::PickResult volumeClickPick;
  tc.pick(volumeClick, volumeClickPick);
  volumeClick.setPickResult(std::move(volumeClickPick));
  CHECK(tc.mouseClick(volumeClick));
  CHECK(tool.volumeBrush()->bounds() == vm::bbox3d{{32, 32, 64}, {96, 96, 128}});

  // Extrude top face of volume upward by +32u (Z = 128 -> 160)
  auto faceDown = makeInput(vm::vec3d{64, 64, 128});
  mdl::PickResult volumePick;
  tc.pick(faceDown, volumePick);
  faceDown.setPickResult(std::move(volumePick));
  auto faceTracker = tc.acceptMouseDrag(faceDown);
  REQUIRE(faceTracker != nullptr);
  auto faceUp = makeInput(vm::vec3d{64, 64, 160});
  CHECK(faceTracker->update(faceUp));
  faceTracker->end(faceUp);
  CHECK(tool.volumeBrush()->bounds().max.z() == vm::approx{160.0});

  // Undo restores Z = 128, Redo restores Z = 160, Undo x2 steps back to 2D polygon!
  REQUIRE(tool.undo());
  CHECK(tool.volumeBrush()->bounds().max.z() == vm::approx{128.0});
  REQUIRE(tool.redo());
  CHECK(tool.volumeBrush()->bounds().max.z() == vm::approx{160.0});
  REQUIRE(tool.undo());
  REQUIRE(tool.undo());
  CHECK_FALSE(tool.hasVolume());
  CHECK(tool.hasPolygon());

  // Re-redo both back to full volume and verify backing out clears pseudo-volume
  REQUIRE(tool.redo());
  REQUIRE(tool.redo());
  REQUIRE(tool.hasVolume());
  REQUIRE(tool.deactivate());
  CHECK_FALSE(tool.hasVolume());
  CHECK_FALSE(tool.hasPolygon());
  CHECK_FALSE(tool.canUndo());

  // Reactivate, recreate volume, and verify Enter (performSubtract) subtracts cleanly
  REQUIRE(tool.activate());
  REQUIRE(tool.setVolumeFromBounds(vm::bbox3d{{32, 32, 64}, {96, 96, 128}}));
  REQUIRE(tool.performSubtract());
  CHECK_FALSE(tool.hasVolume());
  CHECK_FALSE(tool.canUndo());
  CHECK(map.worldNode().defaultLayer()->childCount() > 2u);
}

TEST_CASE("GeometryTools.BrushToolPrimitiveShapesDrawAndApplyToSelection")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* targetBrush = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone")
    | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {targetBrush}}});

  AssembleBrushTool tool{document};
  REQUIRE(tool.activate());

  // 1. Drawing native QuadSphere in 2D via AssembleBrushToolController2D
  tool.setShapeKind(DrawShapeToolExtensionKind::QuadSphere);
  tool.extensionManager().parameters().setQuadSphereSubdivisions(2);

  AssembleBrushToolController2D controller2d{tool};
  ToolController& tc2d = controller2d;
  const gl::OrthographicCamera orthoCam{
    1.0f,
    8000.0f,
    gl::Camera::Viewport{0, 0, 1000, 1000},
    vm::vec3f{0.0f, 0.0f, 1000.0f},
    vm::vec3f{0.0f, 0.0f, -1.0f},
    vm::vec3f{0.0f, 1.0f, 0.0f}};

  auto make2DInput = [&](const vm::vec3d& pt) {
    const auto winPt = orthoCam.project(vm::vec3f{pt});
    const float topDownY = static_cast<float>(orthoCam.viewport().height) - winPt.y();
    const vm::ray3d ray{orthoCam.pickRay(winPt.x(), topDownY)};
    InputState st{winPt.x(), topDownY};
    st.setPickRequest(PickRequest{ray, orthoCam});
    st.mouseDown(MouseButtons::Left);
    return st;
  };

  auto dragStart = make2DInput(vm::vec3d{-64, -64, 0});
  auto tracker2d = tc2d.acceptMouseDrag(dragStart);
  REQUIRE(tracker2d != nullptr);
  auto dragEnd = make2DInput(vm::vec3d{64, 64, 0});
  CHECK(tracker2d->update(dragEnd));
  CHECK(tool.hasBrushes());
  tracker2d->end(dragEnd);
  // Stage 2: QuadSphere enters 3D volume extrusion with a non-flat 3D preview
  REQUIRE(tool.hasPendingShapeVolume());
  CHECK(tool.hasBrushes());
  CHECK(tool.pendingShapeVolume()->currentBounds.size().z() >= 64.0);
  // Stage 1 release arms Stage 2 without committing prematurely; then a move + click commits
  tc2d.mouseUp(dragEnd);
  REQUIRE(tool.hasPendingShapeVolume());
  auto stage2Move = make2DInput(vm::vec3d{64, 192, 0});
  stage2Move.mouseUp(MouseButtons::Left);
  tc2d.mouseMove(stage2Move);
  auto stage2Click = make2DInput(vm::vec3d{64, 192, 0});
  tc2d.mouseDown(stage2Click);
  CHECK(tc2d.mouseClick(stage2Click));
  CHECK_FALSE(tool.hasPendingShapeVolume());
  CHECK_FALSE(tool.hasBrushes());
  REQUIRE(map.selection().brushes.size() == 1u);
  CHECK(map.selection().brushes.front()->brush().faceCount() == 24u);
  CHECK(map.selection().brushes.front()->logicalBounds().size().z() >= 64.0);
  for (const auto& face : map.selection().brushes.front()->brush().faces())
  {
    CHECK(face.vertexCount() == 4u);
  }

  // 2. Apply Cylinder primitive directly to targetBrush in 3D & verify native geometry ops
  mdl::deselectAll(map);
  mdl::selectNodes(map, {targetBrush});
  tool.setShapeKind(DrawShapeToolExtensionKind::Cylinder);
  REQUIRE(tool.applyShapeToSelection());
  REQUIRE(map.selection().brushes.size() == 1u);
  auto* reshapedBrush = map.selection().brushes.front();
  CHECK(reshapedBrush->brush().faceCount() == 10u);

  // Verify the reshaped native brush works with TwistTool
  TwistTool twist{document};
  REQUIRE(twist.activate());
  twist.setSlices(3);
  twist.beginTwistDrag();
  twist.applyTwistDrag(2u, 0.25);
  CHECK(twist.hasPreview());
  twist.commitTwist();
  twist.deactivate();
}

TEST_CASE("GeometryTools.AssemblePatchToolFreeformShapesApplyAndUndo")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* floorBrush = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-128, -128, -16}, {128, 128, 0}}, "stone")
    | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {floorBrush}}});

  const vm::vec3f dir = vm::normalize(vm::vec3f{0.0f, 1.0f, -0.6f});
  const vm::vec3f right = vm::normalize(vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f}));
  const vm::vec3f up = vm::cross(right, dir);
  const gl::PerspectiveCamera cam{
    90.0f,
    1.0f,
    8000.0f,
    gl::Camera::Viewport{0, 0, 1000, 1000},
    vm::vec3f{0.0f, -200.0f, 160.0f},
    dir,
    up};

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
    st.setPickResult(std::move(pr));
    return st;
  };

  AssemblePatchTool tool{document};
  AssemblePatchToolController3D controller{tool};
  ToolController& tc = controller;
  REQUIRE(tool.activate());
  CHECK_FALSE(tool.groupCreatedPatches());

  SECTION("Freeform click vertices, tool undo/redo, and Enter creates flat patch")
  {
    CHECK(tc.mouseClick(makeInput(vm::vec3d{-32, -32, 0})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{32, -32, 0})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{32, 32, 0})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{-32, 32, 0})));
    CHECK(tool.polyhedron().polygon());
    CHECK(tool.polyhedron().vertexCount() == 4u);

    REQUIRE(tool.undo());
    CHECK(tool.polyhedron().vertexCount() == 3u);
    REQUIRE(tool.redo());
    CHECK(tool.polyhedron().vertexCount() == 4u);

    REQUIRE(tool.createFlatPatchesFromPolyhedron());
    CHECK(tool.polyhedron().empty());
    CHECK(map.selection().patches.size() == 1u);
    CHECK(map.selection().groups.empty());
  }

  SECTION("Freeform Shift-drag extrudes a 3D multi-face separable patch shell")
  {
    CHECK(tc.mouseClick(makeInput(vm::vec3d{-32, -32, 0})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{32, -32, 0})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{32, 32, 0})));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{-32, 32, 0})));

    auto shiftDown = makeInput(vm::vec3d{0, 0, 0}, MouseButtons::Left, ModifierKeys::Shift);
    auto tracker = tc.acceptMouseDrag(shiftDown);
    REQUIRE(tracker != nullptr);
    auto shiftUp = makeInput(vm::vec3d{0, 0, 64}, MouseButtons::Left, ModifierKeys::Shift);
    CHECK(tracker->update(shiftUp));
    CHECK(tool.hasPreviewPatches());
    tracker->end(shiftUp);

    CHECK_FALSE(tool.hasPreviewPatches());
    CHECK(tool.polyhedron().empty());
    REQUIRE(map.selection().patches.size() == 6u);
    CHECK(map.selection().groups.empty());
  }

  SECTION("3D Drag draws Sheet & QuadSphere patches, and Apply to Selection separates brush faces cleanly")
  {
    tool.setShapeKind(PatchShapeKind::Sheet);
    auto sDown = makeInput(vm::vec3d{-32, -32, 0});
    auto sTracker = tc.acceptMouseDrag(sDown);
    REQUIRE(sTracker != nullptr);
    auto sUp = makeInput(vm::vec3d{32, 32, 0});
    CHECK(sTracker->update(sUp));
    sTracker->end(sUp);
    REQUIRE(map.selection().patches.size() == 1u);

    // Apply Cuboid patch to floorBrush -> 6 ungrouped separable PatchNodes
    mdl::deselectAll(map);
    mdl::selectNodes(map, {floorBrush});
    tool.setShapeKind(PatchShapeKind::Cuboid);
    REQUIRE(tool.applyShapeToSelection());
    CHECK(map.selection().groups.empty());
    REQUIRE(map.selection().patches.size() == 6u);

    // Individual face can be selected, translated, or deleted independently!
    auto* firstFace = map.selection().patches.front();
    auto* secondFace = map.selection().patches[1];
    const auto originalSecondPos = secondFace->patch().controlPoint(0u, 0u).xyz();
    mdl::deselectAll(map);
    mdl::selectNodes(map, {firstFace});
    REQUIRE(mdl::translateSelection(map, vm::vec3d{0, 0, 128}));
    CHECK(secondFace->patch().controlPoint(0u, 0u).xyz() == originalSecondPos);
    mdl::removeSelectedNodes(map);
    CHECK(secondFace->parent() != nullptr);

    // Remaining faces work with BendTool without errors
    mdl::selectNodes(map, {secondFace});
    BendTool bend{document};
    REQUIRE(bend.activate());
    CHECK(bend.slices() >= BendTool::MinSlices);
    const auto faceBounds = secondFace->logicalBounds();
    if (bend.beginBend(faceBounds.max, vm::vec3d{0, 0, 1}))
    {
      bend.updateBend(faceBounds.max + vm::vec3d{0, 0, 32});
      bend.commitBend();
    }
    bend.deactivate();
  }
}

TEST_CASE("GeometryTools.3DVolumeDrawingForConesSpheresStairsAndArches")
{
  // Classification checks
  CHECK(uses3DVolumeDraw(DrawShapeToolExtensionKind::Cone));
  CHECK(uses3DVolumeDraw(DrawShapeToolExtensionKind::UvSphere));
  CHECK(uses3DVolumeDraw(DrawShapeToolExtensionKind::IcoSphere));
  CHECK(uses3DVolumeDraw(DrawShapeToolExtensionKind::QuadSphere));
  CHECK(uses3DVolumeDraw(DrawShapeToolExtensionKind::Stairs));
  CHECK(uses3DVolumeDraw(DrawShapeToolExtensionKind::Arch));
  CHECK_FALSE(uses3DVolumeDraw(DrawShapeToolExtensionKind::Cuboid));
  CHECK_FALSE(uses3DVolumeDraw(DrawShapeToolExtensionKind::Cylinder));

  CHECK(uses3DVolumeDraw(PatchShapeKind::Cone));
  CHECK(uses3DVolumeDraw(PatchShapeKind::UvSphere));
  CHECK(uses3DVolumeDraw(PatchShapeKind::IcoSphere));
  CHECK(uses3DVolumeDraw(PatchShapeKind::QuadSphere));
  CHECK(uses3DVolumeDraw(PatchShapeKind::Stairs));
  CHECK(uses3DVolumeDraw(PatchShapeKind::Arch));
  CHECK_FALSE(uses3DVolumeDraw(PatchShapeKind::Freeform));
  CHECK_FALSE(uses3DVolumeDraw(PatchShapeKind::Sheet));
  CHECK_FALSE(uses3DVolumeDraw(PatchShapeKind::Cuboid));
  CHECK_FALSE(uses3DVolumeDraw(PatchShapeKind::Cylinder));

  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* floorBrush = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-256, -256, -16}, {256, 256, 0}}, "stone")
    | kdl::value()};
  auto* wallBrush = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{256, -256, 0}, {272, 256, 256}}, "stone")
    | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {floorBrush, wallBrush}}});

  const vm::vec3f dir = vm::normalize(vm::vec3f{0.0f, 1.0f, -0.45f});
  const vm::vec3f right = vm::normalize(vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f}));
  const vm::vec3f up = vm::cross(right, dir);
  const gl::PerspectiveCamera cam{
    90.0f,
    1.0f,
    8000.0f,
    gl::Camera::Viewport{0, 0, 1000, 1000},
    vm::vec3f{0.0f, -320.0f, 180.0f},
    dir,
    up};

  auto makeInput = [&](
                     const vm::vec3d& worldPt,
                     const MouseButtonState btn = MouseButtons::None,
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
    st.setPickResult(std::move(pr));
    return st;
  };

  SECTION("AssembleBrushTool 3D draws Cone, Sphere, Stairs, and Arch with custom height and unwarped UVs")
  {
    AssembleBrushTool tool{document};
    AssembleBrushToolController3D controller{tool};
    ToolController& tc = controller;
    REQUIRE(tool.activate());

    for (const auto kind : {
           DrawShapeToolExtensionKind::Cone,
           DrawShapeToolExtensionKind::UvSphere,
           DrawShapeToolExtensionKind::Stairs,
           DrawShapeToolExtensionKind::Arch})
    {
      mdl::deselectAll(map);
      tool.setShapeKind(kind);

      // Stage 1: drag 128x128 base footprint on floor (z=0)
      auto s1Start = makeInput(vm::vec3d{-64, -64, 0}, MouseButtons::Left);
      auto tracker = tc.acceptMouseDrag(s1Start);
      REQUIRE(tracker != nullptr);
      auto s1End = makeInput(vm::vec3d{64, 64, 0}, MouseButtons::Left);
      CHECK(tracker->update(s1End));
      tracker->end(s1End);

      // Must enter Stage 2 (not commit a flat 1-grid-unit pancake!)
      REQUIRE(tool.hasPendingShapeVolume());
      CHECK(tool.pendingShapeVolume()->extrusionAxis == vm::axis::z);
      CHECK(tool.pendingShapeVolume()->currentBounds.size().z() >= 64.0);

      // Stage 2: move mouse up to z = 192 -> live 3D volume reaches 192 height
      auto s2Move = makeInput(vm::vec3d{64, 64, 192}, MouseButtons::None);
      tc.mouseMove(s2Move);
      CHECK(tool.pendingShapeVolume()->currentBounds.size().z() == Catch::Approx(192.0).margin(16.0));

      // Click LMB commits native 3D brushes directly with unwarped default UV scale
      auto s2Click = makeInput(vm::vec3d{64, 64, 192}, MouseButtons::Left);
      CHECK(tc.mouseClick(s2Click));
      CHECK_FALSE(tool.hasPendingShapeVolume());

      const auto selBounds = map.selectionBounds();
      REQUIRE(selBounds.has_value());
      CHECK(selBounds->size().z() >= 160.0);

      // Verify UVs are native unwarped (scale 1.0, not scale-tool stretched)
      for (const auto* brushNode : map.selection().allBrushes())
      {
        for (const auto& face : brushNode->brush().faces())
        {
          CHECK(std::abs(face.uvAttributes().scale.x()) == Catch::Approx(1.0f));
          CHECK(std::abs(face.uvAttributes().scale.y()) == Catch::Approx(1.0f));
        }
      }

      // Clear created shape so the next iteration picks the floor cleanly
      mdl::removeSelectedNodes(map);
    }

    // Verify drawing on a vertical wall face extrudes along the wall normal (X axis)
    mdl::deselectAll(map);
    tool.setShapeKind(DrawShapeToolExtensionKind::Cone);
    auto wallStart = makeInput(vm::vec3d{256, -32, 32}, MouseButtons::Left);
    auto wallTracker = tc.acceptMouseDrag(wallStart);
    REQUIRE(wallTracker != nullptr);
    auto wallEnd = makeInput(vm::vec3d{256, 32, 96}, MouseButtons::Left);
    CHECK(wallTracker->update(wallEnd));
    wallTracker->end(wallEnd);
    REQUIRE(tool.hasPendingShapeVolume());
    CHECK(tool.pendingShapeVolume()->extrusionAxis == vm::axis::x);
    CHECK(tc.cancel());
    CHECK_FALSE(tool.hasPendingShapeVolume());
  }

  SECTION("Shift 1:1 lock, RMB/Esc cancel, and Cuboid single-drag behavior")
  {
    AssembleBrushTool tool{document};
    AssembleBrushToolController3D controller{tool};
    ToolController& tc = controller;
    REQUIRE(tool.activate());

    // Cone: Shift locks height to max planar footprint (192x64 -> height 192)
    tool.setShapeKind(DrawShapeToolExtensionKind::Cone);
    auto s1Start = makeInput(vm::vec3d{-96, -32, 0}, MouseButtons::Left);
    auto tracker = tc.acceptMouseDrag(s1Start);
    REQUIRE(tracker != nullptr);
    auto s1End = makeInput(vm::vec3d{96, 32, 0}, MouseButtons::Left);
    CHECK(tracker->update(s1End));
    tracker->end(s1End);
    REQUIRE(tool.hasPendingShapeVolume());

    auto shiftMove = makeInput(vm::vec3d{96, 32, 48}, MouseButtons::None, ModifierKeys::Shift);
    tc.mouseMove(shiftMove);
    CHECK(tool.pendingShapeVolume()->currentBounds.size().z() == Catch::Approx(192.0).margin(16.0));

    // RMB click cancels Stage 2 cleanly without adding any brushes
    const size_t beforeCount = map.worldNode().defaultLayer()->childCount();
    CHECK(tc.mouseClick(makeInput(vm::vec3d{96, 32, 48}, MouseButtons::Right)));
    CHECK_FALSE(tool.hasPendingShapeVolume());
    CHECK_FALSE(tool.hasBrushes());
    CHECK(map.worldNode().defaultLayer()->childCount() == beforeCount);

    // Cuboid still commits immediately on single drag (no Stage 2)
    tool.setShapeKind(DrawShapeToolExtensionKind::Cuboid);
    auto cStart = makeInput(vm::vec3d{-32, -32, 0}, MouseButtons::Left);
    auto cTracker = tc.acceptMouseDrag(cStart);
    REQUIRE(cTracker != nullptr);
    auto cEnd = makeInput(vm::vec3d{32, 32, 0}, MouseButtons::Left);
    CHECK(cTracker->update(cEnd));
    cTracker->end(cEnd);
    CHECK_FALSE(tool.hasPendingShapeVolume());
    CHECK(map.selection().brushes.size() == 1u);
  }

  SECTION("AssemblePatchTool 3D draws Cone, QuadSphere, Stairs, and Arch in full 3D")
  {
    AssemblePatchTool tool{document};
    AssemblePatchToolController3D controller{tool};
    ToolController& tc = controller;
    REQUIRE(tool.activate());

    for (const auto kind : {
           PatchShapeKind::Cone,
           PatchShapeKind::QuadSphere,
           PatchShapeKind::Stairs,
           PatchShapeKind::Arch})
    {
      mdl::deselectAll(map);
      tool.setShapeKind(kind);

      auto s1Start = makeInput(vm::vec3d{-64, -64, 0}, MouseButtons::Left);
      auto tracker = tc.acceptMouseDrag(s1Start);
      REQUIRE(tracker != nullptr);
      auto s1End = makeInput(vm::vec3d{64, 64, 0}, MouseButtons::Left);
      CHECK(tracker->update(s1End));
      tracker->end(s1End);

      REQUIRE(tool.hasPendingShapeVolume());
      CHECK(tool.hasPreviewPatches());

      auto s2Move = makeInput(vm::vec3d{64, 64, 160}, MouseButtons::None);
      tc.mouseMove(s2Move);
      CHECK(tool.pendingShapeVolume()->currentBounds.size().z() >= 128.0);

      CHECK(tc.mouseClick(makeInput(vm::vec3d{64, 64, 160}, MouseButtons::Left)));
      CHECK_FALSE(tool.hasPendingShapeVolume());
      const auto selBounds = map.selectionBounds();
      REQUIRE(selBounds.has_value());
      CHECK(selBounds->size().z() >= 128.0);
      mdl::removeSelectedNodes(map);
    }
  }
}

TEST_CASE("GeometryTools.BendToolVertexSelectionAndImmediateArrowBending")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  // Vertical pillar [0..32] x [0..32] x [0..128] on an 8-unit grid
  map.grid().setSize(3);
  auto* pillar = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {32, 32, 128}}, "stone") | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {pillar}}});
  mdl::selectNodes(map, {pillar});

  BendTool bend{document};
  REQUIRE(bend.activate());
  bend.setSlices(4);
  CHECK_FALSE(bend.hasSelectedHandle());

  // Select top corner vertex handle (32, 32, 128)
  bend.selectVertexHandle(vm::vec3d{32, 32, 128}, false);
  REQUIRE(bend.hasSelectedHandle());
  CHECK(bend.selectedVertices().size() == 1u);

  // Step 1: Arrow Right (+16 X) immediately bends & commits into 4 slabs (no Enter needed)
  REQUIRE(bend.moveSelectedHandle(vm::vec3d{16, 0, 0}));
  CHECK(map.selection().brushes.size() == 4u);
  const auto boundsAfterStep1 = map.selectionBounds();
  REQUIRE(boundsAfterStep1.has_value());
  CHECK(boundsAfterStep1->max.x() > 36.0);

  // Step 2: Second Arrow Right (+16 X) bends further from original snapshot — still 4 slabs, NOT 16!
  REQUIRE(bend.moveSelectedHandle(vm::vec3d{16, 0, 0}));
  CHECK(map.selection().brushes.size() == 4u);
  const auto boundsAfterStep2 = map.selectionBounds();
  REQUIRE(boundsAfterStep2.has_value());
  CHECK(boundsAfterStep2->max.x() > boundsAfterStep1->max.x());

  // Step 3 & 4: Stepping back twice (-16 X, -16 X) restores the exact 1 original unbent pillar
  REQUIRE(bend.moveSelectedHandle(vm::vec3d{-16, 0, 0}));
  CHECK(map.selection().brushes.size() == 4u);
  REQUIRE(bend.moveSelectedHandle(vm::vec3d{-16, 0, 0}));
  CHECK(map.selection().brushes.size() == 1u);
  const auto restoredBounds = map.selectionBounds();
  REQUIRE(restoredBounds.has_value());
  CHECK(restoredBounds->min == vm::approx{vm::vec3d{0, 0, 0}});
  CHECK(restoredBounds->max == vm::approx{vm::vec3d{32, 32, 128}});

  // PgUp (+16 Z) on a corner vertex bends vertically as well!
  REQUIRE(bend.moveSelectedHandle(vm::vec3d{0, 0, 16}));
  CHECK(map.selection().brushes.size() == 4u);

  // Undo (Ctrl+Z) restores original brush and clears stale bent-tip handles/session
  REQUIRE(map.canUndoCommand());
  map.undoCommand();
  CHECK(map.selection().brushes.size() == 1u);
  CHECK_FALSE(bend.hasSelectedHandle());

  // Selecting a handle and hitting Esc (cancel()) deselects the handle cleanly
  bend.selectVertexHandle(vm::vec3d{32, 32, 128}, false);
  REQUIRE(bend.hasSelectedHandle());
  CHECK(bend.cancel());
  CHECK_FALSE(bend.hasSelectedHandle());
  CHECK_FALSE(bend.cancel());
}

TEST_CASE("GeometryTools.BendToolCommitBendUpdatesInPlaceHandles")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* pillar = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {32, 32, 128}}, "stone") | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {pillar}}});
  mdl::selectNodes(map, {pillar});

  BendTool bend{document};
  REQUIRE(bend.activate());
  bend.setSlices(1);

  bend.selectVertexHandle(vm::vec3d{32, 32, 128}, false);
  REQUIRE(bend.selectedVertices().size() == 1u);
  REQUIRE(bend.beginBendFromSelectedVertices());
  bend.updateBend(vm::vec3d{64, 32, 128});
  REQUIRE(bend.hasPreview());
  REQUIRE(bend.commitBend());

  REQUIRE(bend.selectedVertices().size() == 1u);
  CHECK(bend.selectedVertices().front().x() > 40.0);
  bend.deactivate();
}

TEST_CASE("GeometryTools.BevelToolSpatialPickEdgeLargeSelection")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  // 80 brushes (> SpatialPickThreshold = 64); leave brush 0 unselected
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

  BevelTool tool{document};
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
    const float topDownY = static_cast<float>(vp.height) - winPt.y();
    const vm::ray3d ray{cam3D.pickRay(winPt.x(), topDownY)};

    const auto hit = tool.pickEdge(ray, cam3D, 8.0);
    REQUIRE(hit.has_value());
    REQUIRE(hit->hasType(BevelTool::BrushEdgeHitType));
    CHECK(hit->target<BevelBrushEdge>().brushNode == targetBrush);
  }

  // 2D orthographic pick hits the target selected brush and ignores unselected brush 0
  {
    const gl::OrthographicCamera cam2D{
      1.0f,
      8000.0f,
      vp,
      vm::vec3f{416.0f, 512.0f, 512.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};
    const auto winPt = cam2D.project(vm::vec3f{targetEdgeMid});
    const float topDownY = static_cast<float>(vp.height) - winPt.y();
    const vm::ray3d ray{cam2D.pickRay(winPt.x(), topDownY)};

    const auto hit = tool.pickEdge(ray, cam2D, 8.0);
    REQUIRE(hit.has_value());
    REQUIRE(hit->hasType(BevelTool::BrushEdgeHitType));
    CHECK(hit->target<BevelBrushEdge>().brushNode == targetBrush);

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

  // 70 patches (> SpatialPickThreshold = 64): spatial patch tree picks accurately and
  // invalidates when patches move
  mdl::deselectAll(map);
  std::vector<mdl::Node*> patchNodes;
  patchNodes.reserve(70u);
  mdl::PatchNode* targetPatch = nullptr;
  for (size_t i = 0u; i < 70u; ++i)
  {
    const double x = static_cast<double>(i % 10u) * 128.0;
    const double y = static_cast<double>(i / 10u) * 128.0;
    auto* p = makeFlatPatchNode({x, y, 0.0}, 64.0, 64.0);
    patchNodes.push_back(p);
    if (i == 35u)
    {
      targetPatch = p;
    }
  }
  REQUIRE(targetPatch != nullptr);
  REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), patchNodes}}).empty());
  mdl::selectNodes(map, patchNodes);

  const gl::OrthographicCamera patchCam{
    1.0f,
    8000.0f,
    vp,
    vm::vec3f{672.0f, 416.0f, 512.0f},
    vm::vec3f{0.0f, 0.0f, -1.0f},
    vm::vec3f{0.0f, 1.0f, 0.0f}};
  {
    const auto winPt = patchCam.project(vm::vec3f{672.0f, 448.0f, 0.0f});
    const vm::ray3d ray{
      patchCam.pickRay(winPt.x(), static_cast<float>(vp.height) - winPt.y())};
    const auto hit = tool.pickEdge(ray, patchCam, 8.0);
    REQUIRE(hit.has_value());
    REQUIRE(hit->hasType(BevelTool::PatchEdgeHitType));
    CHECK(hit->target<BevelPatchEdge>().patchNode == targetPatch);
  }

  // Move selected patches by +32 X; picking the new right edge at x = 736 must succeed
  REQUIRE(mdl::translateSelection(map, {32.0, 0.0, 0.0}));
  {
    const auto winPt = patchCam.project(vm::vec3f{736.0f, 416.0f, 0.0f});
    const vm::ray3d ray{
      patchCam.pickRay(winPt.x(), static_cast<float>(vp.height) - winPt.y())};
    const auto hit = tool.pickEdge(ray, patchCam, 8.0);
    REQUIRE(hit.has_value());
    REQUIRE(hit->hasType(BevelTool::PatchEdgeHitType));
    CHECK(hit->target<BevelPatchEdge>().patchNode == targetPatch);
  }

  tool.deactivate();
}

namespace
{

double computeBrushVolume(const mdl::Brush& brush)
{
  double volume = 0.0;
  for (const auto& face : brush.faces())
  {
    const auto verts = face.vertexPositions();
    if (verts.size() < 3u)
    {
      continue;
    }
    const auto& v0 = verts[0];
    for (size_t i = 1u; i + 1u < verts.size(); ++i)
    {
      volume += vm::dot(v0, vm::cross(verts[i], verts[i + 1u])) / 6.0;
    }
  }
  return std::abs(volume);
}

bool brushesOverlapInterior(const mdl::Brush& a, const mdl::Brush& b)
{
  if (!a.bounds().intersects(b.bounds()))
  {
    return false;
  }
  // Sample midpoint of every pair of vertices / center of intersection bbox
  const vm::bbox3d inter{vm::max(a.bounds().min, b.bounds().min),
                         vm::min(a.bounds().max, b.bounds().max)};
  const vm::vec3d size = inter.size();
  if (size.x() <= 1e-3 || size.y() <= 1e-3 || size.z() <= 1e-3)
  {
    return false;
  }
  const auto strictlyInside = [](const mdl::Brush& brush, const vm::vec3d& p) {
    for (const auto& f : brush.faces())
    {
      if (f.boundary().point_distance(p) >= -1e-3)
      {
        return false;
      }
    }
    return true;
  };
  for (int ix = 1; ix <= 3; ++ix)
  {
    for (int iy = 1; iy <= 3; ++iy)
    {
      for (int iz = 1; iz <= 3; ++iz)
      {
        const vm::vec3d sample{
          inter.min.x() + size.x() * (static_cast<double>(ix) / 4.0),
          inter.min.y() + size.y() * (static_cast<double>(iy) / 4.0),
          inter.min.z() + size.z() * (static_cast<double>(iz) / 4.0)};
        if (strictlyInside(a, sample) && strictlyInside(b, sample))
        {
          return true;
        }
      }
    }
  }
  return false;
}

} // namespace

TEST_CASE("GeometryTools.InsetSubtractTextureScaleAndAutoTrim")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create(mdl::MapFixtureConfig{mdl::MapFormat::Valve});
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  SECTION("performSubtract preserves exact non-default texture scale on every face of every fragment")
  {
    const auto testScale = [&](const vm::vec2f customScale) {
      mdl::Brush brush =
        builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "brick")
        | kdl::value();
      for (size_t i = 0u; i < brush.faceCount(); ++i)
      {
        auto uv = brush.face(i).uvAttributes();
        uv.scale = customScale;
        REQUIRE(brush.face(i).setUvAttributes(uv).is_success());
      }

      auto* wall = new mdl::BrushNode{std::move(brush)};
      mdl::addNodes(map, {{&mdl::parentForNodes(map), {wall}}});
      mdl::deselectAll(map);
      mdl::selectNodes(map, {wall});

      ClipTool tool{document};
      REQUIRE(tool.activate());
      // Subtraction volume shares the front/top outer plane with wall to verify outer face
      // attributes are never clobbered by the subtrahend's default scale.
      REQUIRE(tool.setVolumeFromBounds(vm::bbox3d{{32, 32, 64}, {96, 96, 128}}));
      REQUIRE(tool.performSubtract());

      REQUIRE_FALSE(map.selection().brushes.empty());
      for (const auto* fragNode : map.selection().brushes)
      {
        for (const auto& fragFace : fragNode->brush().faces())
        {
          CHECK(fragFace.materialName() == "brick");
          CHECK(fragFace.uvAttributes().scale.x() == Catch::Approx(customScale.x()));
          CHECK(fragFace.uvAttributes().scale.y() == Catch::Approx(customScale.y()));
        }
      }

      tool.deactivate();
      mdl::removeNodes(map, map.selection().nodes);
    };

    testScale(vm::vec2f{0.25f, 0.75f});
    testScale(vm::vec2f{2.0f, 0.5f});
  }

  SECTION("performAutoTrim cuts 4 mitered trim pieces + center (full depth) and + rear (partial depth) preserving volume and texture scale")
  {
    const auto customScale = vm::vec2f{0.25f, 0.75f};
    auto makeScaledBrush = [&]() {
      mdl::Brush brush =
        builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 64}}, "trim_stone")
        | kdl::value();
      for (size_t i = 0u; i < brush.faceCount(); ++i)
      {
        auto uv = brush.face(i).uvAttributes();
        uv.scale = customScale;
        REQUIRE(brush.face(i).setUvAttributes(uv).is_success());
      }
      auto* node = new mdl::BrushNode{std::move(brush)};
      mdl::addNodes(map, {{&mdl::parentForNodes(map), {node}}});
      return node;
    };

    SECTION("Full depth Auto-Trim")
    {
      auto* origNode = makeScaledBrush();
      const double origVol = computeBrushVolume(origNode->brush());
      const auto topIdx = origNode->brush().findFace(vm::vec3d{0, 0, 1});
      REQUIRE(topIdx.has_value());

      ClipTool tool{document};
      REQUIRE(tool.activate());
      CHECK_FALSE(tool.canPerformAutoTrim());

      tool.setTrimWidth(16.0);
      tool.setTrimFullDepth(true);
      tool.setTrimFace(mdl::BrushFaceHandle{origNode, *topIdx});
      CHECK(tool.canPerformAutoTrim());

      // Too-wide trim collapses the 128x128 face
      tool.setTrimWidth(64.0);
      CHECK_FALSE(tool.canPerformAutoTrim());
      tool.setTrimWidth(16.0);
      REQUIRE(tool.canPerformAutoTrim());

      // Enter / performAction delegates to performAutoTrim when trim face is active
      REQUIRE(tool.performAction());
      CHECK_FALSE(tool.hasTrimFace());

      // 4 mitered trim pieces + 1 center piece = 5 total brushes
      std::vector<mdl::BrushNode*> allBrushes;
      for (auto* child : map.worldNode().defaultLayer()->children())
      {
        if (auto* b = dynamic_cast<mdl::BrushNode*>(child))
        {
          allBrushes.push_back(b);
        }
      }
      REQUIRE(allBrushes.size() == 5u);
      CHECK(map.selection().brushes.size() == 4u);

      double totalVol = 0.0;
      for (size_t i = 0u; i < allBrushes.size(); ++i)
      {
        totalVol += computeBrushVolume(allBrushes[i]->brush());
        for (const auto& f : allBrushes[i]->brush().faces())
        {
          CHECK(f.uvAttributes().scale.x() == Catch::Approx(customScale.x()));
          CHECK(f.uvAttributes().scale.y() == Catch::Approx(customScale.y()));
        }
        for (size_t j = i + 1u; j < allBrushes.size(); ++j)
        {
          CHECK_FALSE(brushesOverlapInterior(allBrushes[i]->brush(), allBrushes[j]->brush()));
        }
      }
      CHECK(totalVol == Catch::Approx(origVol).margin(1.0));

      // Verify the 4 selected trim pieces span the full 64u depth
      for (const auto* trimNode : map.selection().brushes)
      {
        CHECK(trimNode->logicalBounds().min.z() == Catch::Approx(0.0));
        CHECK(trimNode->logicalBounds().max.z() == Catch::Approx(64.0));
      }

      // Undo restores single original brush
      REQUIRE(map.canUndoCommand());
      map.undoCommand();
      CHECK(map.worldNode().defaultLayer()->childCount() == 1u);
      tool.deactivate();
    }

    SECTION("Partial depth Auto-Trim produces 4 trim + 1 center + 1 rear brush")
    {
      auto* origNode = makeScaledBrush();
      const double origVol = computeBrushVolume(origNode->brush());
      const auto topIdx = origNode->brush().findFace(vm::vec3d{0, 0, 1});
      REQUIRE(topIdx.has_value());

      ClipTool tool{document};
      REQUIRE(tool.activate());
      tool.setTrimWidth(16.0);
      tool.setTrimFullDepth(false);
      tool.setTrimDepth(16.0);
      tool.setTrimFace(mdl::BrushFaceHandle{origNode, *topIdx});
      REQUIRE(tool.canPerformAutoTrim());
      REQUIRE(tool.performAutoTrim());

      std::vector<mdl::BrushNode*> allBrushes;
      for (auto* child : map.worldNode().defaultLayer()->children())
      {
        if (auto* b = dynamic_cast<mdl::BrushNode*>(child))
        {
          allBrushes.push_back(b);
        }
      }
      REQUIRE(allBrushes.size() == 6u);
      CHECK(map.selection().brushes.size() == 4u);

      double totalVol = 0.0;
      for (size_t i = 0u; i < allBrushes.size(); ++i)
      {
        totalVol += computeBrushVolume(allBrushes[i]->brush());
        for (const auto& f : allBrushes[i]->brush().faces())
        {
          CHECK(f.uvAttributes().scale.x() == Catch::Approx(customScale.x()));
          CHECK(f.uvAttributes().scale.y() == Catch::Approx(customScale.y()));
        }
        for (size_t j = i + 1u; j < allBrushes.size(); ++j)
        {
          CHECK_FALSE(brushesOverlapInterior(allBrushes[i]->brush(), allBrushes[j]->brush()));
        }
      }
      CHECK(totalVol == Catch::Approx(origVol).margin(1.0));

      for (const auto* trimNode : map.selection().brushes)
      {
        CHECK(trimNode->logicalBounds().min.z() == Catch::Approx(48.0));
        CHECK(trimNode->logicalBounds().max.z() == Catch::Approx(64.0));
      }
      tool.deactivate();
    }

    SECTION("Shift+Click picks and toggles Auto-Trim face and node removal clears trim handle safely")
    {
      auto* origNode = makeScaledBrush();
      const auto topIdx = origNode->brush().findFace(vm::vec3d{0, 0, 1});
      REQUIRE(topIdx.has_value());

      ClipTool tool{document};
      REQUIRE(tool.activate());
      ClipToolController3D controller{tool};
      ToolController& tc = controller;

      const vm::ray3d ray{vm::vec3d{64, 64, 128}, vm::vec3d{0, 0, -1}};
      auto pickResult = mdl::PickResult::byDistance();
      mdl::pick(map, ray, pickResult);

      auto inputState = InputState{0.0f, 0.0f};
      inputState.mouseDown(MouseButtons::Left);
      inputState.setModifierKeys(ModifierKeys::Shift);
      inputState.setPickResult(pickResult);

      REQUIRE(tc.mouseClick(inputState));
      REQUIRE(tool.hasTrimFace());
      CHECK(tool.trimFaceHandle()->node() == origNode);
      CHECK(tool.trimFaceHandle()->faceIndex() == *topIdx);

      // Shift+Clicking same face toggles it off
      REQUIRE(tc.mouseClick(inputState));
      CHECK_FALSE(tool.hasTrimFace());

      // Re-select and remove brush: handle must clear cleanly without dangling
      REQUIRE(tc.mouseClick(inputState));
      REQUIRE(tool.hasTrimFace());
      mdl::removeNodes(map, {origNode});
      CHECK_FALSE(tool.hasTrimFace());
      CHECK_FALSE(tool.canPerformAutoTrim());

      tool.deactivate();
    }

    SECTION("ClipTool Subtract in Standard (Paraxial) format preserves exact rotated UV scale")
    {
      auto paraxialFixture = MapDocumentFixture{};
      auto& paraxialDoc = paraxialFixture.create(mdl::MapFixtureConfig{
        .mapFormat = mdl::MapFormat::Standard,
      });
      auto& pMap = paraxialDoc.map();
      const auto pBuilder =
        mdl::BrushBuilder{pMap.worldNode().mapFormat(), pMap.worldBounds()};

      auto brush = pBuilder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 64}}, "stone")
                   | kdl::value();
      for (auto& face : brush.faces())
      {
        auto uv = face.uvAttributes();
        uv.scale = vm::vec2f{0.25f, 0.75f};
        uv.rotation = 30.0f;
        REQUIRE(face.setUvAttributes(uv).is_success());
      }
      auto* brushNode = new mdl::BrushNode{std::move(brush)};
      mdl::addNodes(pMap, {{&mdl::parentForNodes(pMap), {brushNode}}});
      mdl::selectNodes(pMap, {brushNode});

      ClipTool pTool{paraxialDoc};
      REQUIRE(pTool.activate());
      REQUIRE(pTool.setVolumeFromBounds(vm::bbox3d{{32, 32, 32}, {96, 96, 64}}));
      REQUIRE(pTool.performSubtract());

      const auto& resultBrushes = pMap.selection().brushes;
      REQUIRE(!resultBrushes.empty());
      for (const auto* frag : resultBrushes)
      {
        for (const auto& face : frag->brush().faces())
        {
          CHECK(face.uvAttributes().scale.x() == Catch::Approx(0.25f));
          CHECK(face.uvAttributes().scale.y() == Catch::Approx(0.75f));
          CHECK(face.uvAttributes().rotation == Catch::Approx(30.0f));
        }
      }
      pTool.deactivate();
    }
  }
}

TEST_CASE("GeometryTools.UniversalMouseScrollControls")
{
  auto makeScrollInput = [](
                           const float scrollY,
                           const ModifierKeyState mods = ModifierKeys::None,
                           const float scrollX = 0.0f,
                           const float linesPerStep = 3.0f) {
    InputState st{100.0f, 100.0f};
    st.setModifierKeys(mods);
    st.scroll(ScrollSource::Mouse, scrollX, scrollY, linesPerStep);
    return st;
  };

  SECTION("ScrollNotchAccumulator normalizes wheel steps, reverses cleanly, and falls back to scrollX with Shift/Alt")
  {
    ScrollNotchAccumulator acc;
    CHECK(acc.consume(makeScrollInput(3.0f)) == 1);
    CHECK(acc.consume(makeScrollInput(-3.0f)) == -1);
    CHECK(acc.consume(makeScrollInput(1.5f)) == 0);
    CHECK(acc.consume(makeScrollInput(1.5f)) == 1);

    // Sign reversal resets partial positive accumulation
    CHECK(acc.consume(makeScrollInput(1.5f)) == 0);
    CHECK(acc.consume(makeScrollInput(-1.5f)) == 0);
    CHECK(acc.consume(makeScrollInput(-1.5f)) == -1);

    // OS horizontal wheel swap when Shift or Alt is held
    CHECK(acc.consume(makeScrollInput(0.0f, ModifierKeys::Shift, 3.0f)) == 1);
    CHECK(acc.consume(makeScrollInput(0.0f, ModifierKeys::Alt, -3.0f)) == -1);
    CHECK(acc.consume(makeScrollInput(0.0f, ModifierKeys::None, 3.0f)) == 0);

    acc.reset();
    CHECK(acc.consume(makeScrollInput(0.0f)) == 0);
  }

  SECTION("BevelTool default is 1 segment at 8u and scroll controls Segments and Shift+Scroll controls Radius")
  {
    auto fixture = MapDocumentFixture{};
    auto& document = fixture.create();
    auto& map = document.map();
    map.grid().setSize(3); // 8-unit grid
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode}}});
    mdl::selectNodes(map, {brushNode});

    BevelTool tool{document};
    BevelToolController controller{tool};
    REQUIRE(tool.activate());

    CHECK(tool.segments() == 1);
    CHECK(tool.radius() == Catch::Approx(8.0));

    // Outside drag with no edges selected: plain scroll is NOT consumed; Shift+Scroll adjusts preloaded radius
    CHECK_FALSE(controller.consumeMouseScroll(makeScrollInput(3.0f)));
    CHECK(tool.segments() == 1);

    CHECK(controller.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));
    CHECK(tool.radius() == Catch::Approx(16.0));

    // Horizontal OS-swapped Shift+Scroll also adjusts preloaded radius
    CHECK(controller.consumeMouseScroll(makeScrollInput(0.0f, ModifierKeys::Shift, 3.0f)));
    CHECK(tool.radius() == Catch::Approx(24.0));

    // Outside drag with edge selected: plain scroll adjusts segments and builds preview
    const vm::segment3d edge{{64, 0, 64}, {64, 64, 64}};
    tool.selectEdge(brushNode, edge, false);
    CHECK(controller.consumeMouseScroll(makeScrollInput(3.0f)));
    CHECK(tool.segments() == 2);
    CHECK(tool.hasPreview());

    CHECK(controller.consumeMouseScroll(makeScrollInput(-3.0f, ModifierKeys::Shift)));
    CHECK(tool.radius() == Catch::Approx(16.0));

    // During drag: plain scroll adjusts dragSegments and Shift+Scroll adjusts dragRadius live
    const gl::PerspectiveCamera cam{
      90.0f,
      1.0f,
      8000.0f,
      gl::Camera::Viewport{0, 0, 800, 600},
      vm::vec3f{128.0f, 32.0f, 160.0f},
      vm::normalize(vm::vec3f{-80.0f, 0.0f, -96.0f}),
      vm::vec3f{0.0f, 0.0f, 1.0f}};
    auto makeCamInput = [&](const vm::vec3d& worldPt) {
      const auto winPt = cam.project(vm::vec3f{worldPt});
      const float topDownY = static_cast<float>(cam.viewport().height) - winPt.y();
      const vm::ray3d ray{cam.pickRay(winPt.x(), topDownY)};
      InputState st{winPt.x(), topDownY};
      st.setPickRequest(PickRequest{ray, cam});
      return st;
    };

    InputState downState = makeCamInput({64.0, 32.0, 64.0});
    downState.mouseDown(MouseButtons::Left);
    mdl::PickResult pr;
    pr.addHit(mdl::Hit{
      BevelTool::BrushEdgeHitType, 10.0, vm::vec3d{64, 32, 64}, BevelBrushEdge{brushNode, edge}});
    downState.setPickResult(std::move(pr));

    auto tracker = controller.acceptMouseDrag(downState);
    REQUIRE(tracker != nullptr);

    InputState pullState = makeCamInput({48.0, 32.0, 64.0});
    pullState.mouseDown(MouseButtons::Left);
    REQUIRE(tracker->update(pullState));
    const double baseDragRadius = tool.dragRadius();
    const int baseDragSegs = tool.dragSegments();

    InputState shiftScrollUp = pullState;
    shiftScrollUp.setModifierKeys(ModifierKeys::Shift);
    shiftScrollUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
    tracker->mouseScroll(shiftScrollUp);
    CHECK(tool.dragRadius() == Catch::Approx(baseDragRadius + 8.0));
    const int segsAfterShift = tool.dragSegments();

    InputState plainScrollUp = pullState;
    plainScrollUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
    tracker->mouseScroll(plainScrollUp);
    CHECK(tool.dragSegments() == segsAfterShift + 1);
    CHECK(tool.dragSegments() > baseDragSegs);
    // Preloaded radius remained untouched during drag
    CHECK(tool.radius() == Catch::Approx(16.0));
    tracker->cancel();
  }

  SECTION("TwistToolController and BendToolController scroll adjusts Slices")
  {
    auto fixture = MapDocumentFixture{};
    auto& document = fixture.create();
    auto& map = document.map();
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-32, -32, 0}, {32, 32, 128}}, "stone")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode}}});
    mdl::selectNodes(map, {brushNode});

    // TwistToolController
    {
      TwistTool tool{document};
      TwistToolController3D controller{tool};
      REQUIRE(tool.activate());

      const int initialSlices = tool.slices();
      // Fresh activation auto-selects default cardinal anchor, but idle scroll must not
      // be consumed until the user explicitly selects an anchor or starts a drag
      CHECK_FALSE(controller.consumeMouseScroll(makeScrollInput(3.0f)));
      CHECK(tool.slices() == initialSlices);

      REQUIRE(!tool.anchors().empty());
      tool.selectAnchor(tool.anchors().front());
      CHECK(controller.consumeMouseScroll(makeScrollInput(3.0f)));
      CHECK(tool.slices() == initialSlices + 1);
      CHECK(controller.consumeMouseScroll(makeScrollInput(-3.0f)));
      CHECK(tool.slices() == initialSlices);
      // Shift+Scroll is not consumed by Twist
      CHECK_FALSE(controller.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));

      // During ring drag
      const gl::PerspectiveCamera cam{
        90.0f,
        1.0f,
        8000.0f,
        gl::Camera::Viewport{0, 0, 800, 600},
        vm::vec3f{128.0f, 128.0f, 192.0f},
        vm::normalize(vm::vec3f{-128.0f, -128.0f, -128.0f}),
        vm::vec3f{0.0f, 0.0f, 1.0f}};
      InputState dragDown{400.0f, 300.0f};
      dragDown.mouseDown(MouseButtons::Left);
      dragDown.setPickRequest(PickRequest{vm::ray3d{cam.pickRay(400.0f, 300.0f)}, cam});
      mdl::PickResult pr;
      pr.addHit(mdl::Hit{
        TwistTool::RingHitType, 10.0, tool.widgetCenter() + vm::vec3d{16, 0, 0}, 0});
      dragDown.setPickResult(std::move(pr));

      auto tracker = static_cast<ToolController&>(controller).acceptMouseDrag(dragDown);
      REQUIRE(tracker != nullptr);
      tracker->mouseScroll(makeScrollInput(3.0f));
      CHECK(tool.slices() == initialSlices + 1);
      tracker->cancel();
      tool.deactivate();
    }

    // BendToolController
    {
      BendTool tool{document};
      BendToolController controller{tool};
      REQUIRE(tool.activate());

      const int initialSlices = tool.slices();
      CHECK_FALSE(controller.consumeMouseScroll(makeScrollInput(3.0f)));

      tool.selectVertexHandle(vm::vec3d{32, 32, 128}, false);
      CHECK(controller.consumeMouseScroll(makeScrollInput(3.0f)));
      CHECK(tool.slices() == initialSlices + 1);
      CHECK(controller.consumeMouseScroll(makeScrollInput(-3.0f)));
      CHECK(tool.slices() == initialSlices);
      CHECK_FALSE(controller.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));

      // During face handle drag
      const gl::PerspectiveCamera cam{
        90.0f,
        1.0f,
        8000.0f,
        gl::Camera::Viewport{0, 0, 800, 600},
        vm::vec3f{160.0f, 0.0f, 128.0f},
        vm::normalize(vm::vec3f{-160.0f, 0.0f, -64.0f}),
        vm::vec3f{0.0f, 0.0f, 1.0f}};
      InputState dragDown{400.0f, 300.0f};
      dragDown.mouseDown(MouseButtons::Left);
      dragDown.setPickRequest(PickRequest{vm::ray3d{cam.pickRay(400.0f, 300.0f)}, cam});
      BendHandleData handleData;
      handleData.center = vm::vec3d{0, 0, 128};
      handleData.normal = vm::vec3d{0, 0, 1};
      handleData.brushNode = brushNode;
      mdl::PickResult pr;
      pr.addHit(mdl::Hit{BendTool::FaceHandleHitType, 10.0, vm::vec3d{0, 0, 128}, handleData});
      dragDown.setPickResult(std::move(pr));

      auto tracker = controller.acceptMouseDrag(dragDown);
      REQUIRE(tracker != nullptr);
      tracker->mouseScroll(makeScrollInput(3.0f));
      CHECK(tool.slices() == initialSlices + 1);
      tracker->cancel();
      tool.deactivate();
    }
  }

  SECTION("ClipToolController scroll adjusts Trim Width and Shift+Scroll adjusts Trim Depth only when Full Depth is unchecked")
  {
    auto fixture = MapDocumentFixture{};
    auto& document = fixture.create();
    auto& map = document.map();
    map.grid().setSize(3); // 8-unit grid
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode}}});
    const auto topIdx = brushNode->brush().findFace(vm::vec3d{0, 0, 1});
    REQUIRE(topIdx.has_value());

    ClipTool tool{document};
    ClipToolController3D controller{tool};
    ToolController& tc = controller;
    REQUIRE(tool.activate());

    // Without trim face, scroll is not consumed
    CHECK_FALSE(tc.consumeMouseScroll(makeScrollInput(3.0f)));
    CHECK_FALSE(tc.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));

    tool.setTrimFace(mdl::BrushFaceHandle{brushNode, *topIdx});
    const double initialWidth = tool.trimWidth();
    const double initialDepth = tool.trimDepth();

    // Plain scroll adjusts Trim Width by grid step (8u)
    CHECK(tc.consumeMouseScroll(makeScrollInput(3.0f)));
    CHECK(tool.trimWidth() == Catch::Approx(initialWidth + 8.0));

    // Full Depth checked: Shift+Scroll consumes scroll without changing Trim Depth
    tool.setTrimFullDepth(true);
    CHECK(tc.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));
    CHECK(tool.trimDepth() == Catch::Approx(initialDepth));

    // Full Depth unchecked: Shift+Scroll adjusts Trim Depth by grid step (8u) and returns true
    tool.setTrimFullDepth(false);
    CHECK(tc.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));
    CHECK(tool.trimDepth() == Catch::Approx(initialDepth + 8.0));

    tool.deactivate();
  }

  SECTION("applyDrawShapeScroll and Brush controllers handle all brush shapes")
  {
    auto fixture = MapDocumentFixture{};
    auto& document = fixture.create();
    auto& map = document.map();
    map.grid().setSize(3); // 8-unit grid
    const auto& grid = map.grid();

    DrawShapeToolParameters params;

    // Cylinder: Wheel = Sides / ScalableCircle precision, Shift+Scroll = Axis cycle
    params.setCircleShape(mdl::EdgeAlignedCircle{8u});
    params.setAxis(vm::axis::z);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Cylinder, grid, 1, false));
    CHECK(std::get<mdl::EdgeAlignedCircle>(params.circleShape()).numSides == 9u);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Cylinder, grid, 1, true));
    CHECK(params.axis() == vm::axis::x);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Cylinder, grid, 1, true));
    CHECK(params.axis() == vm::axis::y);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Cylinder, grid, 1, true));
    CHECK(params.axis() == vm::axis::z);

    params.setCircleShape(mdl::ScalableCircle{0u});
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Cylinder, grid, 1, false));
    CHECK(std::get<mdl::ScalableCircle>(params.circleShape()).precision == 1u);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Cylinder, grid, 10, false));
    CHECK(std::get<mdl::ScalableCircle>(params.circleShape()).precision == 3u);

    // Cone: Wheel = Sides, Shift+Scroll = Axis
    params.setCircleShape(mdl::VertexAlignedCircle{6u});
    params.setAxis(vm::axis::x);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Cone, grid, -1, false));
    CHECK(std::get<mdl::VertexAlignedCircle>(params.circleShape()).numSides == 5u);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Cone, grid, 1, true));
    CHECK(params.axis() == vm::axis::y);

    // Arch: Wheel = Sides, Shift+Scroll = Thickness
    params.setCircleShape(mdl::EdgeAlignedCircle{8u});
    params.setThickness(16.0);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Arch, grid, 2, false));
    CHECK(std::get<mdl::EdgeAlignedCircle>(params.circleShape()).numSides == 10u);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Arch, grid, 1, true));
    CHECK(params.thickness() == Catch::Approx(24.0));

    // UV Sphere: Wheel = Sides, Shift+Scroll = Rings
    params.setCircleShape(mdl::EdgeAlignedCircle{8u});
    params.setNumRings(8u);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::UvSphere, grid, 1, false));
    CHECK(std::get<mdl::EdgeAlignedCircle>(params.circleShape()).numSides == 9u);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::UvSphere, grid, 2, true));
    CHECK(params.numRings() == 10u);

    // Ico Sphere: Wheel = Accuracy (1..4)
    params.setAccuracy(1u);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::IcoSphere, grid, 1, false));
    CHECK(params.accuracy() == 2u);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::IcoSphere, grid, 10, false));
    CHECK(params.accuracy() == 4u);
    CHECK_FALSE(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::IcoSphere, grid, 1, true));

    // Quad Sphere: Wheel = Subdivisions (1..6)
    params.setQuadSphereSubdivisions(2u);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::QuadSphere, grid, 1, false));
    CHECK(params.quadSphereSubdivisions() == 3u);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::QuadSphere, grid, 10, false));
    CHECK(params.quadSphereSubdivisions() == 6u);
    CHECK_FALSE(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::QuadSphere, grid, 1, true));

    // Stairs: Wheel = Step Height, Shift+Scroll = Stair Direction
    params.setStepHeight(16.0);
    params.setStairDirection(DrawShapeToolParameters::StairDirection::PosX);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Stairs, grid, 1, false));
    CHECK(params.stepHeight() == Catch::Approx(24.0));
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Stairs, grid, 1, true));
    CHECK(params.stairDirection() == DrawShapeToolParameters::StairDirection::NegX);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Stairs, grid, 1, true));
    CHECK(params.stairDirection() == DrawShapeToolParameters::StairDirection::PosY);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Stairs, grid, 1, true));
    CHECK(params.stairDirection() == DrawShapeToolParameters::StairDirection::NegY);
    CHECK(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Stairs, grid, 1, true));
    CHECK(params.stairDirection() == DrawShapeToolParameters::StairDirection::PosX);

    // Cuboid: no numeric fields -> returns false
    CHECK_FALSE(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Cuboid, grid, 1, false));
    CHECK_FALSE(applyDrawShapeScroll(params, DrawShapeToolExtensionKind::Cuboid, grid, 1, true));

    // Controller integration during pending 3D volume extrusion across 2D & 3D controllers
    const auto makePendingDraft = [&]() {
      return makeShapeVolumeDraft(
        vm::bbox3d{{0, 0, 0}, {64, 64, 0}},
        vm::vec3d{64, 64, 0},
        vm::axis::z,
        0.0,
        1.0,
        100.0f,
        100.0f,
        grid,
        map.worldBounds());
    };

    // AssembleBrushToolController2D & 3D
    {
      AssembleBrushTool tool{document};
      AssembleBrushToolController2D ctrl2D{tool};
      AssembleBrushToolController3D ctrl3D{tool};
      REQUIRE(tool.activate());
      tool.setShapeKind(DrawShapeToolExtensionKind::Arch);
      tool.extensionManager().parameters().setCircleShape(mdl::EdgeAlignedCircle{8u});
      tool.extensionManager().parameters().setThickness(16.0);

      // Without pending volume, consumeMouseScroll returns false
      CHECK_FALSE(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f)));
      CHECK_FALSE(static_cast<ToolController&>(ctrl3D).consumeMouseScroll(makeScrollInput(3.0f)));

      tool.beginShapeVolumeExtrusion(makePendingDraft());
      CHECK(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f)));
      CHECK(
        std::get<mdl::EdgeAlignedCircle>(tool.extensionManager().parameters().circleShape())
          .numSides
        == 9u);
      CHECK(static_cast<ToolController&>(ctrl3D).consumeMouseScroll(
        makeScrollInput(3.0f, ModifierKeys::Shift)));
      CHECK(tool.extensionManager().parameters().thickness() == Catch::Approx(24.0));
      tool.cancelPendingShapeVolume();
      tool.deactivate();
    }

    // DrawShapeToolController2D & 3D
    {
      DrawShapeTool tool{document};
      DrawShapeToolController2D ctrl2D{tool, document};
      DrawShapeToolController3D ctrl3D{tool, document};
      tool.extensionManager().setCurrentExtensionIndex(
        static_cast<size_t>(DrawShapeToolExtensionKind::UvSphere));
      tool.extensionManager().parameters().setCircleShape(mdl::EdgeAlignedCircle{8u});
      tool.extensionManager().parameters().setNumRings(8u);

      CHECK_FALSE(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f)));
      CHECK_FALSE(ctrl3D.consumeMouseScroll(makeScrollInput(3.0f)));

      tool.beginShapeVolumeExtrusion(makePendingDraft());
      CHECK(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f)));
      CHECK(
        std::get<mdl::EdgeAlignedCircle>(tool.extensionManager().parameters().circleShape())
          .numSides
        == 9u);
      CHECK(ctrl3D.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));
      CHECK(tool.extensionManager().parameters().numRings() == 9u);
      tool.cancelPendingShapeVolume();
    }
  }

  SECTION("AssemblePatchToolController handles all 10 PatchShapeKind scroll mappings")
  {
    auto fixture = MapDocumentFixture{};
    auto& document = fixture.create();
    auto& map = document.map();
    map.grid().setSize(3); // 8-unit grid
    const auto& grid = map.grid();

    AssemblePatchTool tool{document};
    AssemblePatchToolController2D ctrl2D{tool};
    AssemblePatchToolController3D ctrl3D{tool};
    REQUIRE(tool.activate());

    const auto makePendingDraft = [&]() {
      return makeShapeVolumeDraft(
        vm::bbox3d{{0, 0, 0}, {64, 64, 0}},
        vm::vec3d{64, 64, 0},
        vm::axis::z,
        0.0,
        1.0,
        100.0f,
        100.0f,
        grid,
        map.worldBounds());
    };

    const gl::OrthographicCamera topCam{
      1.0f,
      8000.0f,
      gl::Camera::Viewport{0, 0, 800, 600},
      vm::vec3f{32.0f, 32.0f, 512.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};
    auto make2DInput = [&](const vm::vec3d& worldPt) {
      const auto winPt = topCam.project(vm::vec3f{worldPt});
      const float topDownY = static_cast<float>(topCam.viewport().height) - winPt.y();
      const vm::ray3d ray{topCam.pickRay(winPt.x(), topDownY)};
      InputState st{winPt.x(), topDownY};
      st.setPickRequest(PickRequest{ray, topCam});
      return st;
    };

    // 1. Freeform: active while polyhedron is non-empty -> Wheel=Rows, Shift+Scroll=Cols
    tool.setShapeKind(PatchShapeKind::Freeform);
    tool.setPointRowCount(3u);
    tool.setPointColumnCount(3u);
    CHECK_FALSE(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f)));
    tool.updatePolyhedron(mdl::Polyhedron3{std::vector<vm::vec3d>{
      vm::vec3d{0, 0, 0}, vm::vec3d{64, 0, 0}, vm::vec3d{64, 64, 0}, vm::vec3d{0, 64, 0}}});
    CHECK(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f)));
    CHECK(tool.pointRowCount() == 5u);
    CHECK(tool.pointColumnCount() == 3u);
    CHECK(ctrl3D.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));
    CHECK(tool.pointColumnCount() == 5u);

    // 2. Cuboid (during drag): Wheel=Rows, Shift+Scroll=Cols
    tool.setShapeKind(PatchShapeKind::Cuboid);
    tool.setPointRowCount(3u);
    tool.setPointColumnCount(3u);
    {
      InputState down = make2DInput({0.0, 0.0, 0.0});
      down.mouseDown(MouseButtons::Left);
      auto tracker = static_cast<ToolController&>(ctrl2D).acceptMouseDrag(down);
      REQUIRE(tracker != nullptr);
      InputState drag = make2DInput({64.0, 64.0, 0.0});
      drag.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(drag));

      InputState scrollUp = drag;
      scrollUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
      tracker->mouseScroll(scrollUp);
      CHECK(tool.pointRowCount() == 5u);
      CHECK(tool.pointColumnCount() == 3u);

      InputState shiftScrollUp = drag;
      shiftScrollUp.setModifierKeys(ModifierKeys::Shift);
      shiftScrollUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
      tracker->mouseScroll(shiftScrollUp);
      CHECK(tool.pointColumnCount() == 5u);
      tracker->cancel();
    }

    // 3. Sheet (during drag): Wheel=Rows&Cols density, Shift+Scroll=Axis cycle
    tool.setShapeKind(PatchShapeKind::Sheet);
    tool.setPointRowCount(3u);
    tool.setPointColumnCount(3u);
    tool.extensionManager().parameters().setAxis(vm::axis::z);
    {
      InputState down = make2DInput({0.0, 0.0, 0.0});
      down.mouseDown(MouseButtons::Left);
      auto tracker = static_cast<ToolController&>(ctrl2D).acceptMouseDrag(down);
      REQUIRE(tracker != nullptr);
      InputState drag = make2DInput({64.0, 64.0, 0.0});
      drag.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(drag));

      InputState scrollUp = drag;
      scrollUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
      tracker->mouseScroll(scrollUp);
      CHECK(tool.pointRowCount() == 5u);
      CHECK(tool.pointColumnCount() == 5u);

      InputState shiftScrollUp = drag;
      shiftScrollUp.setModifierKeys(ModifierKeys::Shift);
      shiftScrollUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
      tracker->mouseScroll(shiftScrollUp);
      CHECK(tool.extensionManager().parameters().axis() == vm::axis::x);
      CHECK(tool.hasPreviewPatches());
      tracker->cancel();
    }

    // 4. Cylinder (during drag): Wheel=Rows&Cols density, Shift+Scroll=Axis cycle
    tool.setShapeKind(PatchShapeKind::Cylinder);
    tool.setPointRowCount(3u);
    tool.setPointColumnCount(3u);
    tool.extensionManager().parameters().setAxis(vm::axis::z);
    {
      InputState down = make2DInput({0.0, 0.0, 0.0});
      down.mouseDown(MouseButtons::Left);
      auto tracker = static_cast<ToolController&>(ctrl2D).acceptMouseDrag(down);
      REQUIRE(tracker != nullptr);
      InputState drag = make2DInput({64.0, 64.0, 0.0});
      drag.mouseDown(MouseButtons::Left);
      REQUIRE(tracker->update(drag));

      InputState scrollUp = drag;
      scrollUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
      tracker->mouseScroll(scrollUp);
      CHECK(tool.pointRowCount() == 5u);
      CHECK(tool.pointColumnCount() == 5u);

      InputState shiftScrollUp = drag;
      shiftScrollUp.setModifierKeys(ModifierKeys::Shift);
      shiftScrollUp.scroll(ScrollSource::Mouse, 0.0f, 3.0f, 3.0f);
      tracker->mouseScroll(shiftScrollUp);
      CHECK(tool.extensionManager().parameters().axis() == vm::axis::x);
      tracker->cancel();
    }

    // 5. QuadSphere (pending 3D volume): Wheel=Rows, Shift+Scroll=Cols
    tool.setShapeKind(PatchShapeKind::QuadSphere);
    tool.setPointRowCount(3u);
    tool.setPointColumnCount(3u);
    tool.beginShapeVolumeExtrusion(makePendingDraft());
    CHECK(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f)));
    CHECK(tool.pointRowCount() == 5u);
    CHECK(tool.pointColumnCount() == 3u);
    CHECK(ctrl3D.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));
    CHECK(tool.pointColumnCount() == 5u);
    tool.cancelPendingShapeVolume();

    // 6. Cone (pending 3D volume): Wheel=Rows&Cols, Shift+Scroll=Axis
    tool.setShapeKind(PatchShapeKind::Cone);
    tool.setPointRowCount(3u);
    tool.setPointColumnCount(3u);
    tool.extensionManager().parameters().setAxis(vm::axis::x);
    tool.beginShapeVolumeExtrusion(makePendingDraft());
    CHECK(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f)));
    CHECK(tool.pointRowCount() == 5u);
    CHECK(tool.pointColumnCount() == 5u);
    CHECK(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));
    CHECK(tool.extensionManager().parameters().axis() == vm::axis::y);
    tool.cancelPendingShapeVolume();

    // 7. Arch (pending 3D volume): Wheel=Rows&Cols, Shift+Scroll=Thickness
    tool.setShapeKind(PatchShapeKind::Arch);
    tool.setPointRowCount(3u);
    tool.setPointColumnCount(3u);
    tool.extensionManager().parameters().setThickness(16.0);
    tool.beginShapeVolumeExtrusion(makePendingDraft());
    CHECK(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f)));
    CHECK(tool.pointRowCount() == 5u);
    CHECK(tool.pointColumnCount() == 5u);
    CHECK(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));
    CHECK(tool.extensionManager().parameters().thickness() == Catch::Approx(24.0));
    tool.cancelPendingShapeVolume();

    // 8. UvSphere (pending 3D volume): Wheel=Rows&Cols, Shift+Scroll=Axis
    tool.setShapeKind(PatchShapeKind::UvSphere);
    tool.setPointRowCount(3u);
    tool.setPointColumnCount(3u);
    tool.extensionManager().parameters().setAxis(vm::axis::y);
    tool.beginShapeVolumeExtrusion(makePendingDraft());
    CHECK(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f)));
    CHECK(tool.pointRowCount() == 5u);
    CHECK(tool.pointColumnCount() == 5u);
    CHECK(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));
    CHECK(tool.extensionManager().parameters().axis() == vm::axis::z);
    tool.cancelPendingShapeVolume();

    // 9. IcoSphere (pending 3D volume): Wheel=Accuracy (1..4), Shift+Scroll returns false
    tool.setShapeKind(PatchShapeKind::IcoSphere);
    tool.extensionManager().parameters().setAccuracy(1u);
    tool.beginShapeVolumeExtrusion(makePendingDraft());
    CHECK(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f)));
    CHECK(tool.extensionManager().parameters().accuracy() == 2u);
    CHECK_FALSE(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));
    tool.cancelPendingShapeVolume();

    // 10. Stairs (pending 3D volume): Wheel=Step Height, Shift+Scroll=Stair Direction
    tool.setShapeKind(PatchShapeKind::Stairs);
    tool.extensionManager().parameters().setStepHeight(16.0);
    tool.extensionManager().parameters().setStairDirection(
      DrawShapeToolParameters::StairDirection::PosX);
    tool.beginShapeVolumeExtrusion(makePendingDraft());
    CHECK(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f)));
    CHECK(tool.extensionManager().parameters().stepHeight() == Catch::Approx(24.0));
    CHECK(ctrl2D.consumeMouseScroll(makeScrollInput(3.0f, ModifierKeys::Shift)));
    CHECK(
      tool.extensionManager().parameters().stairDirection()
      == DrawShapeToolParameters::StairDirection::NegX);
    tool.cancelPendingShapeVolume();

    tool.deactivate();
  }

  SECTION("ScrollNotchAccumulator resets on Shift toggle and ShapeVolumeExtrudeTracker forwards scroll")
  {
    ScrollNotchAccumulator acc;
    CHECK(acc.consume(makeScrollInput(1.5f, ModifierKeys::None)) == 0);
    // Switching to Shift discards previous plain-wheel fractional accumulation
    CHECK(acc.consume(makeScrollInput(1.5f, ModifierKeys::Shift)) == 0);
    CHECK(acc.consume(makeScrollInput(1.5f, ModifierKeys::Shift)) == 1);

    int scrollCalls = 0;
    auto tracker = makeShapeVolumeExtrudeTracker(
      [](const InputState&) {},
      []() {},
      []() {},
      [&](const InputState&) { ++scrollCalls; });
    REQUIRE(tracker != nullptr);
    tracker->mouseScroll(makeScrollInput(3.0f));
    CHECK(scrollCalls == 1);
    tracker->cancel();
  }
}

TEST_CASE("GeometryTools.BevelToolChainSelectionAndDeselection")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* brushA = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
  auto* brushB = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{128, 0, 0}, {192, 64, 64}}, "stone") | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushA, brushB}}});

  const vm::vec3f dir = vm::normalize(vm::vec3f{0.0f, 0.35f, -0.93f});
  const vm::vec3f right = vm::normalize(vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f}));
  const vm::vec3f up = vm::cross(right, dir);
  const gl::PerspectiveCamera cam{
    90.0f,
    1.0f,
    8000.0f,
    gl::Camera::Viewport{0, 0, 1000, 1000},
    vm::vec3f{96.0f, -120.0f, 300.0f},
    dir,
    up};

  BevelTool tool{document};
  REQUIRE(tool.activate());

  ToolChain chain;
  chain.append(std::make_unique<BevelToolController>(tool));
  chain.append(std::make_unique<SelectionTool>(document));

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
    chain.pick(st, pr);
    st.setPickResult(std::move(pr));
    return st;
  };

  const vm::vec3d brushACenter{32, 32, 64};
  const vm::vec3d brushAEdge{64, 32, 64};
  const vm::vec3d brushBCenter{160, 32, 64};
  const vm::vec3d emptySpace{-200, -200, 0};

  SECTION("No edge selected: plain clicks deselect/reselect and Ctrl+click adds")
  {
    mdl::selectNodes(map, {brushA});
    REQUIRE(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
    REQUIRE_FALSE(tool.hasSelectedEdges());

    // Plain click empty space is a no-op while Bevel remains active (keeps brush A selected)
    CHECK(chain.mouseClick(makeInput(emptySpace)));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
    CHECK(tool.active());

    // Nothing selected + plain click Brush A selects A (Bevel remains active)
    mdl::deselectAll(map);
    CHECK(chain.mouseClick(makeInput(brushACenter)));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
    CHECK(tool.active());

    // Plain click Brush B swaps selection to B
    CHECK(chain.mouseClick(makeInput(brushBCenter)));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushB});

    // Select A again, then Ctrl+click Brush B adds B
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushA});
    CHECK(chain.mouseClick(makeInput(brushBCenter, ModifierKeys::CtrlCmd)));
    CHECK(map.selection().brushes.size() == 2u);
    CHECK(brushA->selected());
    CHECK(brushB->selected());
  }

  SECTION("Edge selected: empty space is no-op, Esc clears edge, clicking Brush B swaps directly, Ctrl+click adds")
  {
    mdl::selectNodes(map, {brushA});
    CHECK(chain.mouseClick(makeInput(brushAEdge)));
    REQUIRE(tool.hasSelectedEdges());

    // Plain click empty space is a no-op (preserves both Edge 1 and Brush A)
    CHECK(chain.mouseClick(makeInput(emptySpace)));
    CHECK(tool.hasSelectedEdges());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    // Esc / cancel() clears Edge 1 while keeping Brush A selected
    CHECK(chain.cancel());
    CHECK_FALSE(tool.hasSelectedEdges());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    // Clicking Brush B while an edge is selected on A swaps selection directly to B and clears stale edge
    CHECK(chain.mouseClick(makeInput(brushAEdge)));
    REQUIRE(tool.hasSelectedEdges());

    CHECK(chain.mouseClick(makeInput(brushBCenter)));
    CHECK_FALSE(tool.hasSelectedEdges());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushB});

    // Ctrl+click Brush B while Edge 1 is selected adds Brush B without clearing Edge 1
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushA});
    CHECK(chain.mouseClick(makeInput(brushAEdge)));
    REQUIRE(tool.hasSelectedEdges());

    CHECK(chain.mouseClick(makeInput(brushBCenter, ModifierKeys::CtrlCmd)));
    CHECK(tool.hasSelectedEdges());
    CHECK(brushA->selected());
    CHECK(brushB->selected());
  }

  SECTION("Stale previewFailed state persists on empty-space click and clears on cancel()")
  {
    mdl::selectNodes(map, {brushA});
    const vm::segment3d invalidEdge{{0, 0, 0}, {1, 1, 1}};
    tool.selectEdge(brushA, invalidEdge, false);
    tool.updatePreview();
    REQUIRE(tool.previewFailed());
    REQUIRE_FALSE(tool.hasPreview());
    // Toggle off the edge so only stale previewFailed() remains
    tool.selectEdge(brushA, invalidEdge, true);
    REQUIRE_FALSE(tool.hasSelectedEdges());
    REQUIRE(tool.previewFailed());

    // Empty-space click is a no-op while armed (keeps brush selected)
    CHECK(chain.mouseClick(makeInput(emptySpace)));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    // cancel() clears stale previewFailed() while keeping brush selected
    CHECK(tool.cancel());
    CHECK_FALSE(tool.previewFailed());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    // Verify cancel() on a fresh stale previewFailed() state
    tool.selectEdge(brushA, invalidEdge, false);
    tool.updatePreview();
    tool.selectEdge(brushA, invalidEdge, true);
    REQUIRE(tool.previewFailed());
    CHECK(tool.cancel());
    CHECK_FALSE(tool.previewFailed());
  }

  SECTION("Shift+click off edge consumes click without switching to face selection")
  {
    mdl::selectNodes(map, {brushA});
    CHECK(chain.mouseClick(makeInput(brushBCenter, ModifierKeys::Shift)));
    CHECK_FALSE(map.selection().hasAnyFaces());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    CHECK(chain.mouseDoubleClick(makeInput(brushBCenter, ModifierKeys::Shift)));
    CHECK_FALSE(map.selection().hasAnyFaces());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
  }

  tool.deactivate();
}

TEST_CASE("GeometryTools.ClipToolChainSelectionAndDeselection")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* brushA = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone") | kdl::value()};
  auto* brushB = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{256, 0, 0}, {384, 128, 128}}, "stone") | kdl::value()};
  auto* groupBrush = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-256, 0, 0}, {-128, 128, 128}}, "stone")
    | kdl::value()};
  auto* groupNode = new mdl::GroupNode{mdl::Group{"TestGroup"}};
  groupNode->addChild(groupBrush);

  mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushA, brushB, groupNode}}});

  const vm::vec3f dir3D = vm::normalize(vm::vec3f{0.0f, 0.35f, -0.93f});
  const vm::vec3f right3D = vm::normalize(vm::cross(dir3D, vm::vec3f{0.0f, 0.0f, 1.0f}));
  const vm::vec3f up3D = vm::cross(right3D, dir3D);
  const gl::PerspectiveCamera cam3D{
    90.0f,
    1.0f,
    8000.0f,
    gl::Camera::Viewport{0, 0, 1000, 1000},
    vm::vec3f{64.0f, -220.0f, 450.0f},
    dir3D,
    up3D};

  const gl::OrthographicCamera cam2D{
    1.0f,
    8000.0f,
    gl::Camera::Viewport{0, 0, 1000, 1000},
    vm::vec3f{64.0f, 64.0f, 500.0f},
    vm::vec3f{0.0f, 0.0f, -1.0f},
    vm::vec3f{0.0f, 1.0f, 0.0f}};

  const vm::vec3d brushACenter{64, 64, 128};
  const vm::vec3d brushBCenter{320, 64, 128};
  const vm::vec3d groupCenter{-192, 64, 128};
  const vm::vec3d emptySpace{64, -220, 0};

  auto runIdleAndNoSelectionChecks = [&](const bool is3D) {
    ClipTool tool{document};
    REQUIRE(tool.activate());

    ToolChain chain;
    ClipToolControllerBase* clipController = nullptr;
    if (is3D)
    {
      auto ctrl = std::make_unique<ClipToolController3D>(tool);
      clipController = ctrl.get();
      chain.append(std::move(ctrl));
    }
    else
    {
      auto ctrl = std::make_unique<ClipToolController2D>(tool);
      clipController = ctrl.get();
      chain.append(std::move(ctrl));
    }
    chain.append(std::make_unique<SelectionTool>(document));

    const gl::Camera& cam = is3D ? static_cast<const gl::Camera&>(cam3D)
                                 : static_cast<const gl::Camera&>(cam2D);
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
      auto pr = is3D
                  ? mdl::PickResult::byDistance()
                  : mdl::PickResult::bySize(vm::find_abs_max_component(ray.direction));
      mdl::pick(map, ray, pr);
      chain.pick(st, pr);
      st.setPickResult(std::move(pr));
      return st;
    };

    // Idle with Brush A selected
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushA});
    REQUIRE(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    // Plain drag on unselected Brush B returns nullptr; in 3D empty-space drag is also nullptr
    if (is3D)
    {
      CHECK(chain.acceptMouseDrag(makeInput(emptySpace)) == nullptr);
      // In 3D, clicking empty space is a no-op (never deselects selected brush)
      CHECK(chain.mouseClick(makeInput(emptySpace)));
      CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
    }
    CHECK(chain.acceptMouseDrag(makeInput(brushBCenter)) == nullptr);
    CHECK_FALSE(tool.hasPoints());

    // Nothing selected: plain click Brush A selects A, subsequent click places point 1
    mdl::deselectAll(map);
    CHECK(chain.mouseClick(makeInput(brushACenter)));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
    CHECK_FALSE(tool.hasPoints());

    CHECK(chain.mouseClick(makeInput(vm::vec3d{32, 32, 128})));
    CHECK(tool.hasPoints());
    CHECK(tool.pointCount() == 1u);
    tool.clearVolume();

    // Double-clicking unselected Brush B while Brush A is selected arms Face Clip on B
    // while keeping Brush A selected
    CHECK(chain.mouseClick(makeInput(brushBCenter)));
    CHECK(clipController->hasPendingSelectionSwap());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
    CHECK(chain.mouseDoubleClick(makeInput(brushBCenter)));
    CHECK_FALSE(clipController->hasPendingSelectionSwap());
    CHECK(tool.canClip());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
    CHECK(tool.reset());

    // Plain single-click unselected Brush B defers swap; flushing selects B
    CHECK(chain.mouseClick(makeInput(brushBCenter)));
    CHECK(clipController->hasPendingSelectionSwap());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
    CHECK(clipController->flushPendingSelectionSwap());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushB});
    CHECK_FALSE(tool.hasPoints());

    // Ctrl+click Brush A adds A to selection
    CHECK(chain.mouseClick(makeInput(brushACenter, ModifierKeys::CtrlCmd)));
    CHECK(brushA->selected());
    CHECK(brushB->selected());
    CHECK_FALSE(tool.hasPoints());

    // In 3D: unselected brush in front of selected Brush A defers swap to front brush (no click-through!)
    // In 2D wireframe: a smaller overlapping unselected brush in PickResult::bySize must NOT
    // hijack clip point #1 from the currently selected brushA.
    auto* frontBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{16, 16, 160}, {112, 112, 224}}, "stone")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {frontBrush}}});
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushA});
    REQUIRE(brushA->selected());
    REQUIRE_FALSE(frontBrush->selected());

    if (is3D)
    {
      CHECK(chain.acceptMouseDrag(makeInput(vm::vec3d{64, 64, 224})) == nullptr);
      CHECK(chain.mouseClick(makeInput(vm::vec3d{64, 64, 224})));
      CHECK(clipController->hasPendingSelectionSwap());
      CHECK(clipController->flushPendingSelectionSwap());
      CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{frontBrush});
      CHECK_FALSE(tool.hasPoints());
    }
    else
    {
      CHECK(chain.mouseClick(makeInput(vm::vec3d{64, 64, 224})));
      CHECK_FALSE(clipController->hasPendingSelectionSwap());
      CHECK(tool.hasPoints());
      CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
      tool.clearVolume();
    }

    mdl::removeNodes(map, {frontBrush});

    // In 2D (PickResult::bySize), a larger unselected brush at higher Z still lets smaller
    // selected brushA win inside brushA's footprint and selects the larger brush outside it
    if (!is3D)
    {
      auto* largerCeiling = new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{-32, -32, 160}, {160, 160, 224}}, "stone")
        | kdl::value()};
      mdl::addNodes(map, {{&mdl::parentForNodes(map), {largerCeiling}}});
      mdl::deselectAll(map);
      mdl::selectNodes(map, {brushA});

      CHECK(chain.mouseClick(makeInput(vm::vec3d{64, 64, 224})));
      CHECK(tool.hasPoints());
      CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
      tool.clearVolume();

      CHECK(chain.mouseClick(makeInput(vm::vec3d{144, 144, 224})));
      CHECK_FALSE(tool.hasPoints());
      CHECK(clipController->hasPendingSelectionSwap());
      CHECK(clipController->flushPendingSelectionSwap());
      CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{largerCeiling});

      mdl::removeNodes(map, {largerCeiling});
    }

    tool.deactivate();
  };

  SECTION("Idle and no-selection flows in 3D")
  {
    runIdleAndNoSelectionChecks(true);
  }

  SECTION("Idle and no-selection flows in 2D")
  {
    runIdleAndNoSelectionChecks(false);
  }

  SECTION("2D drawing shape, Auto-Trim, 3D volume, and closed group double-click")
  {
    ClipTool tool{document};
    REQUIRE(tool.activate());

    ToolChain chain;
    chain.append(std::make_unique<ClipToolController3D>(tool));
    chain.append(std::make_unique<SelectionTool>(document));

    auto makeInput = [&](
                       const vm::vec3d& worldPt,
                       const ModifierKeyState mods = ModifierKeys::None) {
      const auto winPt = cam3D.project(vm::vec3f{worldPt});
      const float topDownY = static_cast<float>(cam3D.viewport().height) - winPt.y();
      const vm::ray3d ray{cam3D.pickRay(winPt.x(), topDownY)};
      InputState st{winPt.x(), topDownY};
      st.setPickRequest(PickRequest{ray, cam3D});
      st.mouseDown(MouseButtons::Left);
      st.setModifierKeys(mods);
      auto pr = mdl::PickResult::byDistance();
      mdl::pick(map, ray, pr);
      chain.pick(st, pr);
      st.setPickResult(std::move(pr));
      return st;
    };

    // Armed Auto-Trim face: plain click empty space clears trim face while keeping selection
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushA});
    CHECK(chain.mouseClick(makeInput(brushACenter, ModifierKeys::Shift)));
    REQUIRE(tool.hasTrimFace());
    CHECK_FALSE(map.selection().hasAnyFaces());

    CHECK(chain.mouseClick(makeInput(emptySpace)));
    CHECK_FALSE(tool.hasTrimFace());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    // Shift+click off brush face clears trim face and does NOT switch to face selection
    CHECK(chain.mouseClick(makeInput(brushACenter, ModifierKeys::Shift)));
    REQUIRE(tool.hasTrimFace());
    CHECK(chain.mouseClick(makeInput(emptySpace, ModifierKeys::Shift)));
    CHECK_FALSE(tool.hasTrimFace());
    CHECK_FALSE(map.selection().hasAnyFaces());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    // Shift+double-click does NOT select all brush faces and does NOT toggle Auto-Trim off
    CHECK(chain.mouseClick(makeInput(brushACenter, ModifierKeys::Shift)));
    REQUIRE(tool.hasTrimFace());
    CHECK(chain.mouseDoubleClick(makeInput(brushACenter, ModifierKeys::Shift)));
    CHECK(tool.hasTrimFace());
    CHECK_FALSE(map.selection().hasAnyFaces());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});

    // Starting a clip drag on a selected brush clears an armed Auto-Trim face immediately,
    // and cancelling the drag restores the prior Auto-Trim face (L1)
    REQUIRE(tool.hasTrimFace());
    auto drawTracker = chain.acceptMouseDrag(makeInput(vm::vec3d{32, 32, 128}));
    REQUIRE(drawTracker != nullptr);
    CHECK_FALSE(tool.hasTrimFace());
    CHECK(tool.hasPoints());
    drawTracker->cancel();
    CHECK(tool.hasTrimFace());
    tool.clearVolume();

    // H1: Shift+Click Auto-Trim respects closed groups and frontmost occlusion
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushA});
    REQUIRE(map.editorContext().currentGroup() == nullptr);
    CHECK(chain.mouseClick(makeInput(groupCenter, ModifierKeys::Shift)));
    CHECK_FALSE(tool.hasTrimFace());

    mdl::openGroup(map, *groupNode);
    CHECK(chain.mouseClick(makeInput(groupCenter, ModifierKeys::Shift)));
    REQUIRE(tool.hasTrimFace());
    REQUIRE(tool.canPerformAutoTrim());
    mdl::closeGroup(map);
    CHECK_FALSE(tool.hasTrimFace());
    CHECK_FALSE(tool.canPerformAutoTrim());
    tool.clearVolume();

    auto* occludingPatch = makeFlatPatchNode(vm::vec3d{0, 0, 160}, 128.0, 128.0);
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {occludingPatch}}});
    CHECK(chain.mouseClick(makeInput(vm::vec3d{64, 64, 160}, ModifierKeys::Shift)));
    CHECK_FALSE(tool.hasTrimFace());

    // M2: Double-clicking a selected PatchNode is consumed and does not select layer siblings
    mdl::deselectAll(map);
    mdl::selectNodes(map, {occludingPatch});
    CHECK(chain.mouseDoubleClick(makeInput(vm::vec3d{64, 64, 160})));
    CHECK(map.selection().patches == std::vector<mdl::PatchNode*>{occludingPatch});
    CHECK(map.selection().brushes.empty());
    mdl::removeNodes(map, {occludingPatch});
    tool.clearVolume();

    // M3: Adding geometry via Ctrl+Click preserves 2D polygon sketch, while deselecting all clears it
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushA});
    tool.addPoint(vm::vec3d{32, 32, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{96, 32, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{96, 96, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{32, 96, 128}, {{0, 0, 1}});
    REQUIRE(tool.hasPolygon());
    CHECK(chain.mouseClick(makeInput(brushBCenter, ModifierKeys::CtrlCmd)));
    CHECK(brushA->selected());
    CHECK(brushB->selected());
    CHECK(tool.hasPolygon());

    mdl::deselectAll(map);
    CHECK_FALSE(tool.hasPolygon());
    CHECK(chain.mouseClick(makeInput(brushBCenter)));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushB});
    CHECK_FALSE(tool.hasPolygon());

    // Double-click on unselected closed group when idle opens group rather than clipping face
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushA});
    REQUIRE(map.editorContext().currentGroup() == nullptr);
    CHECK(chain.mouseDoubleClick(makeInput(groupCenter)));
    CHECK(map.editorContext().currentGroup() == groupNode);
    CHECK_FALSE(tool.canClip());
    mdl::closeGroup(map);
    REQUIRE(map.editorContext().currentGroup() == nullptr);

    // Active 3D volume: on-volume click consumes, off-volume clicks deselect/reselect/Ctrl-toggle/open group while preserving volume
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushA});
    const vm::bbox3d expectedBounds{{32, 32, 64}, {96, 96, 128}};
    REQUIRE(tool.setVolumeFromBounds(expectedBounds));
    REQUIRE(tool.hasVolume());
    // Record a volume edit so canUndo() is true and verify Shift+Click/Alt+Click cannot wipe it (M1)
    const mdl::Brush prevVol = *tool.volumeBrush();
    REQUIRE(tool.moveVolume(vm::vec3d{0, 0, 8}));
    tool.recordVolumeEdit(prevVol, "Nudge Volume");
    REQUIRE(tool.canUndo());
    const vm::bbox3d nudgedBounds = tool.volumeBrush()->bounds();

    CHECK(chain.mouseClick(makeInput(vm::vec3d{64, 64, 136}, ModifierKeys::Shift)));
    CHECK(tool.hasVolume());
    CHECK(tool.canUndo());
    CHECK_FALSE(tool.hasTrimFace());
    CHECK(tool.volumeBrush()->bounds() == nudgedBounds);

    CHECK(chain.mouseClick(makeInput(brushBCenter, ModifierKeys::Shift)));
    CHECK(tool.hasVolume());
    CHECK(tool.canUndo());
    CHECK_FALSE(tool.hasTrimFace());
    CHECK(tool.volumeBrush()->bounds() == nudgedBounds);

    CHECK(chain.mouseClick(makeInput(vm::vec3d{64, 64, 136}, ModifierKeys::Alt)));
    CHECK(tool.hasVolume());
    CHECK(tool.volumeBrush()->bounds() == nudgedBounds);

    REQUIRE(tool.undo());
    CHECK(tool.volumeBrush()->bounds() == expectedBounds);

    // Click ON volume consumes click and preserves selection
    CHECK(chain.mouseClick(makeInput(vm::vec3d{64, 64, 128})));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
    CHECK(tool.volumeBrush()->bounds() == expectedBounds);

    // Click empty space deselects all while preserving volume bounds
    CHECK(chain.mouseClick(makeInput(emptySpace)));
    CHECK(map.selection().brushes.empty());
    REQUIRE(tool.hasVolume());
    CHECK(tool.volumeBrush()->bounds() == expectedBounds);

    // Click Brush B selects B while preserving volume bounds
    CHECK(chain.mouseClick(makeInput(brushBCenter)));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushB});
    REQUIRE(tool.hasVolume());
    CHECK(tool.volumeBrush()->bounds() == expectedBounds);

    // Ctrl+click toggles selection while preserving volume
    CHECK(chain.mouseClick(makeInput(brushBCenter, ModifierKeys::CtrlCmd)));
    CHECK(map.selection().brushes.empty());
    REQUIRE(tool.hasVolume());
    CHECK(tool.volumeBrush()->bounds() == expectedBounds);

    // Double-click on closed group opens it while preserving volume
    CHECK(chain.mouseDoubleClick(makeInput(groupCenter)));
    CHECK(map.editorContext().currentGroup() == groupNode);
    REQUIRE(tool.hasVolume());
    CHECK(tool.volumeBrush()->bounds() == expectedBounds);
    mdl::closeGroup(map);

    tool.deactivate();
  }
}

TEST_CASE("GeometryTools.InsetShiftHoverHighlightAndGuards")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* brushA = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
  auto* brushB = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{128, 0, 0}, {192, 64, 64}}, "stone") | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushA, brushB}}});
  mdl::selectNodes(map, {brushA});

  ClipTool tool{document};
  ClipToolController3D controller{tool};
  ToolController& tc = controller;
  REQUIRE(tool.activate());

  const auto topA = brushA->brush().findFace(vm::vec3d{0, 0, 1});
  const auto topB = brushB->brush().findFace(vm::vec3d{0, 0, 1});
  REQUIRE(topA.has_value());
  REQUIRE(topB.has_value());

  const auto makeFaceHitInput = [&](mdl::BrushNode* node, size_t faceIdx, ModifierKeyState mods) {
    InputState st{0.0f, 0.0f};
    st.setModifierKeys(mods);
    mdl::PickResult pr;
    pr.addHit(mdl::Hit{
      mdl::BrushNode::BrushHitType,
      10.0,
      node->logicalBounds().center(),
      mdl::BrushFaceHandle{node, faceIdx}});
    st.setPickResult(std::move(pr));
    return st;
  };

  // Shift+hover over selected brush A sets hoveredTrimFaceHandle
  tc.mouseMove(makeFaceHitInput(brushA, *topA, ModifierKeys::Shift));
  REQUIRE(tool.hoveredTrimFaceHandle().has_value());
  CHECK(tool.hoveredTrimFaceHandle()->node() == brushA);
  CHECK(tool.hoveredTrimFaceHandle()->faceIndex() == *topA);

  // Shift+hover over unselected brush B while A is selected ignores B
  tc.mouseMove(makeFaceHitInput(brushB, *topB, ModifierKeys::Shift));
  CHECK_FALSE(tool.hoveredTrimFaceHandle().has_value());

  // Releasing Shift clears hoveredTrimFaceHandle
  tc.mouseMove(makeFaceHitInput(brushA, *topA, ModifierKeys::Shift));
  REQUIRE(tool.hoveredTrimFaceHandle().has_value());
  tc.modifierKeyChange(makeFaceHitInput(brushA, *topA, ModifierKeys::None));
  CHECK_FALSE(tool.hoveredTrimFaceHandle().has_value());

  // With 0 brushes selected, Shift+hover highlights any visible unlocked brush face
  mdl::deselectAll(map);
  tc.mouseMove(makeFaceHitInput(brushB, *topB, ModifierKeys::Shift));
  REQUIRE(tool.hoveredTrimFaceHandle().has_value());
  CHECK(tool.hoveredTrimFaceHandle()->node() == brushB);

  // 0 brushes selected + non-intersecting volume does not modify map
  REQUIRE(tool.setVolumeFromBounds(vm::bbox3d{{-200, -200, -200}, {-100, -100, -100}}));
  CHECK_FALSE(tool.performSubtract());
  tool.clearVolume();

  // 0 brushes selected + intersecting volume only cuts intersecting visible brushA, leaving brushB untouched
  REQUIRE(tool.setVolumeFromBounds(vm::bbox3d{{16, 16, 16}, {48, 48, 48}}));
  REQUIRE(tool.performSubtract());
  CHECK(brushB->parent() == map.worldNode().defaultLayer());
  REQUIRE(map.canUndoCommand());
  map.undoCommand();
  tool.clearVolume();

  // 0 brushes selected + no volume/points/polygon/trim -> ClipTool allows empty-space brush marquee
  mdl::deselectAll(map);
  tool.clearVolume();
  CHECK(tool.interactionPolicy().emptyDrag == EmptySpaceDragPolicy::BrushMarquee);

  // Shift+click is blocked while drawing a 2D polygon (does not wipe polygon)
  mdl::selectNodes(map, {brushA});
  tool.addPoint(vm::vec3d{8, 8, 64}, {{0, 0, 1}});
  tool.addPoint(vm::vec3d{56, 8, 64}, {{0, 0, 1}});
  tool.addPoint(vm::vec3d{56, 56, 64}, {{0, 0, 1}});
  tool.addPoint(vm::vec3d{8, 56, 64}, {{0, 0, 1}});
  REQUIRE(tool.hasPolygon());
  CHECK(tool.interactionPolicy().emptyDrag == EmptySpaceDragPolicy::ToolHandled);
  auto shiftClick = makeFaceHitInput(brushA, *topA, ModifierKeys::Shift);
  shiftClick.mouseDown(MouseButtons::Left);
  CHECK(tc.mouseClick(shiftClick));
  CHECK(tool.hasPolygon());
  CHECK_FALSE(tool.hasTrimFace());

  tool.deactivate();
}

TEST_CASE("GeometryTools.AuditRegressions_LockedClickAndBendUndo")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* brushA = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
  auto* lockedBg = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{128, 0, 0}, {192, 64, 64}}, "sky") | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushA, lockedBg}}});
  lockedBg->setLockState(mdl::LockState::Locked);
  mdl::selectNodes(map, {brushA});

  // 1. Clicking a locked background brush while BevelTool has edges selected is a no-op
  {
    BevelTool bevelTool{document};
    BevelToolController bevelController{bevelTool};
    REQUIRE(bevelTool.activate());
    const vm::segment3d edge{{64, 0, 64}, {64, 64, 64}};
    bevelTool.selectEdge(brushA, edge, false);
    REQUIRE(bevelTool.hasSelectedEdges());

    InputState clickLocked{0.0f, 0.0f};
    clickLocked.mouseDown(MouseButtons::Left);
    auto pr = mdl::PickResult::byDistance();
    pr.addHit(mdl::Hit{
      mdl::BrushNode::BrushHitType,
      20.0,
      lockedBg->logicalBounds().center(),
      mdl::BrushFaceHandle{lockedBg, 0u}});
    clickLocked.setPickResult(std::move(pr));

    CHECK(bevelController.mouseClick(clickLocked));
    CHECK(bevelTool.hasSelectedEdges());
    bevelTool.deactivate();
  }

  // 2. BendTool Undo after slices == 1 in-place bend clears floating selected handle
  {
    BendTool bendTool{document};
    REQUIRE(bendTool.activate());
    bendTool.setSlices(1);
    const BendHandleData topHandle{
      vm::vec3d{32, 32, 64},
      vm::vec3d{0, 0, 1},
      {{0, 0, 64}, {64, 0, 64}, {64, 64, 64}, {0, 64, 64}}};
    bendTool.selectFaceHandle(topHandle);
    REQUIRE(bendTool.hasSelectedHandle());

    REQUIRE(bendTool.beginBend(topHandle.center, topHandle.normal));
    bendTool.updateBend(topHandle.center + vm::vec3d{16, 0, 0});
    REQUIRE(bendTool.commitBend());
    REQUIRE(bendTool.hasSelectedHandle());

    map.undoCommand();
    CHECK_FALSE(bendTool.hasSelectedHandle());
    CHECK_FALSE(bendTool.hasPreview());
    bendTool.deactivate();
  }
}

} // namespace tb::ui

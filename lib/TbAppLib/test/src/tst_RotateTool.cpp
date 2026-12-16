/*
 Copyright (C) 2010 Kristian Duske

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
#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "gl/OrthographicCamera.h"
#include "gl/PerspectiveCamera.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h" // IWYU pragma: keep
#include "mdl/CatchConfig.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/Grid.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/Hit.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/NodeHandleManager.h"
#include "mdl/NodeHandles.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/TestFactory.h"
#include "mdl/TransactionScope.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/EdgeTool.h"
#include "ui/FaceTool.h"
#include "ui/GestureTracker.h"
#include "ui/HandleDragTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/PickRequest.h"
#include "ui/RotateHandle.h"
#include "ui/RotateTool.h"
#include "ui/RotateToolController.h"
#include "ui/ToolController.h"
#include "ui/VertexTool.h"

#include "kd/result.h"

#include "vm/approx.h"
#include "vm/bbox.h"
#include "vm/bbox_io.h" // IWYU pragma: keep
#include "vm/constants.h"
#include "vm/ray.h"
#include "vm/scalar.h"
#include "vm/segment.h"
#include "vm/vec_io.h" // IWYU pragma: keep

#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

TEST_CASE("RotateTool")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();

  auto tool = RotateTool{document};
  tool.activate();

  SECTION("resetRotationCenter")
  {
    auto entity1 = mdl::Entity{};
    entity1.setOrigin(vm::vec3d{8, 16, 32});

    auto entity2 = mdl::Entity{};
    entity2.setOrigin(vm::vec3d{16, 24, 32});

    auto* entityNode1 = new mdl::EntityNode{std::move(entity1)};
    auto* entityNode2 = new mdl::EntityNode{std::move(entity2)};
    auto* brushNode = createBrushNode(map);

    addNodes(map, {{&parentForNodes(map), {entityNode1, entityNode2, brushNode}}});

    SECTION("If nothing is selected")
    {
      tool.resetRotationCenter();
      CHECK(tool.rotationCenter() == vm::bbox3d{}.center());
    }

    SECTION("If a single entity is selected")
    {
      selectNodes(map, {entityNode1});

      tool.resetRotationCenter();
      CHECK(tool.rotationCenter() == vm::vec3d{8, 16, 32});
    }

    SECTION("If multiple entities are selected")
    {
      selectNodes(map, {entityNode1, entityNode2});

      tool.resetRotationCenter();
      CHECK(tool.rotationCenter() == map.grid().snap(map.selectionBounds()->center()));
    }

    SECTION("If a mix of nodes is selected")
    {
      selectNodes(map, {entityNode1, brushNode});

      tool.resetRotationCenter();
      CHECK(tool.rotationCenter() == map.grid().snap(map.selectionBounds()->center()));
    }

    SECTION("If only brushes are selected, uses the center of mass snapped to the grid")
    {
      const auto builder =
        mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
      auto* tetraNode = new mdl::BrushNode{
        builder.createBrush(
          std::vector<vm::vec3d>{{0, 0, 0}, {60, 0, 0}, {0, 60, 0}, {0, 0, 60}},
          "material")
        | kdl::value()};
      addNodes(map, {{&parentForNodes(map), {tetraNode}}});
      selectNodes(map, {tetraNode});

      tool.resetRotationCenter();
      CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{16, 16, 16}});

      // With grid snapping off the pivot is the exact centre of mass.
      map.grid().toggleSnap();
      REQUIRE_FALSE(map.grid().snap());
      tool.resetRotationCenter();
      CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{15, 15, 15}});
      map.grid().toggleSnap();
    }
  }

  SECTION("Component modes: visibility and handle center calculation")
  {
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode}}});
    selectNodes(map, {brushNode});

    auto& handles = map.nodeHandles();

    SECTION("Vertex mode")
    {
      handles.addHandles<mdl::VertexHandle>(*brushNode);
      tool.setComponentMode(RotateTool::ComponentMode::Vertex);

      CHECK_FALSE(tool.hasVisibleHandle());
      CHECK_FALSE(tool.hasTransformTarget());

      handles.selectHandle<mdl::VertexHandle>(mdl::VertexHandle{{0, 0, 0}});
      tool.onComponentSelectionChanged();
      CHECK(tool.hasVisibleHandle());
      CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{0, 0, 0}});

      handles.selectHandle<mdl::VertexHandle>(mdl::VertexHandle{{64, 0, 0}});
      tool.onComponentSelectionChanged();
      CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{32, 0, 0}});
    }

    SECTION("Edge mode")
    {
      handles.addHandles<mdl::EdgeHandle>(*brushNode);
      tool.setComponentMode(RotateTool::ComponentMode::Edge);

      CHECK_FALSE(tool.hasVisibleHandle());
      CHECK_FALSE(tool.hasTransformTarget());

      handles.selectHandle<mdl::EdgeHandle>(
        mdl::EdgeHandle{vm::segment3d{{0, 0, 0}, {64, 0, 0}}});
      tool.onComponentSelectionChanged();
      CHECK(tool.hasVisibleHandle());
      CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{32, 0, 0}});

      handles.selectHandle<mdl::EdgeHandle>(
        mdl::EdgeHandle{vm::segment3d{{0, 64, 0}, {64, 64, 0}}});
      tool.onComponentSelectionChanged();
      CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{32, 32, 0}});
    }

    SECTION("Face mode")
    {
      handles.addHandles<mdl::FaceHandle>(*brushNode);
      tool.setComponentMode(RotateTool::ComponentMode::Face);

      CHECK_FALSE(tool.hasVisibleHandle());
      CHECK_FALSE(tool.hasTransformTarget());

      const auto topIndex = brushNode->brush().findFace(vm::vec3d{0, 0, 1});
      const auto bottomIndex = brushNode->brush().findFace(vm::vec3d{0, 0, -1});
      REQUIRE(topIndex);
      REQUIRE(bottomIndex);

      handles.selectHandle<mdl::FaceHandle>(
        mdl::FaceHandle{brushNode->brush().face(*topIndex).polygon()});
      tool.onComponentSelectionChanged();
      CHECK(tool.hasVisibleHandle());
      CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{32, 32, 64}});

      handles.selectHandle<mdl::FaceHandle>(
        mdl::FaceHandle{brushNode->brush().face(*bottomIndex).polygon()});
      tool.onComponentSelectionChanged();
      CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{32, 32, 32}});
    }
  }

  SECTION("Translate drag: single undo, cancel, and invalid geometry refusal")
  {
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode}}});
    selectNodes(map, {brushNode});
    tool.resetRotationCenter();

    const auto originalBounds = brushNode->logicalBounds();
    const auto originalCenter = tool.rotationCenter();

    SECTION("Whole brush translate commits in one undo step")
    {
      tool.beginTranslate();
      CHECK(tool.applyTranslate({16, 0, 0}) == DragStatus::Continue);
      CHECK(tool.applyTranslate({16, 0, 0}) == DragStatus::Continue);
      CHECK(tool.rotationCenter() == vm::approx{originalCenter + vm::vec3d{32, 0, 0}});
      tool.commitTranslate();

      CHECK(brushNode->logicalBounds() == vm::bbox3d{{32, 0, 0}, {96, 64, 64}});
      map.undoCommand();
      CHECK(brushNode->logicalBounds() == originalBounds);
    }

    SECTION("Cancel mid-drag restores pre-drag geometry and handle center")
    {
      tool.beginTranslate();
      CHECK(tool.applyTranslate({32, 0, 0}) == DragStatus::Continue);
      tool.cancelTranslate();

      CHECK(brushNode->logicalBounds() == originalBounds);
      CHECK(tool.rotationCenter() == vm::approx{originalCenter});
    }

    SECTION("Invalid face translate is denied and keeps last valid state")
    {
      auto& handles = map.nodeHandles();
      handles.addHandles<mdl::FaceHandle>(*brushNode);
      const auto topIndex = brushNode->brush().findFace(vm::vec3d{0, 0, 1});
      REQUIRE(topIndex);
      handles.selectHandle<mdl::FaceHandle>(
        mdl::FaceHandle{brushNode->brush().face(*topIndex).polygon()});
      tool.setComponentMode(RotateTool::ComponentMode::Face);
      tool.resetRotationCenter();

      tool.beginTranslate();
      CHECK(tool.applyTranslate({0, 0, 16}) == DragStatus::Continue);
      CHECK(brushNode->logicalBounds().max.z() == vm::approx{80.0});
      CHECK(tool.rotationCenter().z() == vm::approx{80.0});

      // no face tool is active here, so nothing moves the handles with the brush: do it
      // by hand, as NodeHandleToolBase does when the command has run
      const auto movedTopIndex = brushNode->brush().findFace(vm::vec3d{0, 0, 1});
      REQUIRE(movedTopIndex);
      handles.clear<mdl::FaceHandle>();
      handles.addHandles<mdl::FaceHandle>(*brushNode);
      handles.selectHandle<mdl::FaceHandle>(
        mdl::FaceHandle{brushNode->brush().face(*movedTopIndex).polygon()});

      // Moving the top face down onto the bottom face flattens the brush -> refused
      CHECK(tool.applyTranslate({0, 0, -80}) == DragStatus::Deny);
      CHECK(brushNode->logicalBounds().max.z() == vm::approx{80.0});
      CHECK(tool.rotationCenter().z() == vm::approx{80.0});

      tool.commitTranslate();
      map.undoCommand();
      CHECK(brushNode->logicalBounds() == originalBounds);
    }
  }

  SECTION("Ring drag on face: zero return, 90-degree whole-brush rotation, single undo, cancel")
  {
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-32, -32, -32}, {32, 32, 32}}, "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode}}});
    selectNodes(map, {brushNode});

    auto& handles = map.nodeHandles();
    handles.addHandles<mdl::FaceHandle>(*brushNode);
    const auto topIndex = brushNode->brush().findFace(vm::vec3d{0, 0, 1});
    REQUIRE(topIndex);
    handles.selectHandle<mdl::FaceHandle>(
      mdl::FaceHandle{brushNode->brush().face(*topIndex).polygon()});
    tool.setComponentMode(RotateTool::ComponentMode::Face);
    tool.resetRotationCenter();

    const auto originalBounds = brushNode->logicalBounds();

    tool.beginRotation();
    CHECK(tool.applyRotation({0, 0, 32}, {1, 0, 0}, vm::to_radians(15.0)));
    // Dragging back to 0 degrees must succeed without triggering identity rejection
    CHECK(tool.applyRotation({0, 0, 32}, {1, 0, 0}, 0.0));
    CHECK(brushNode->logicalBounds() == originalBounds);

    // 90-degree tilt around X rotates the entire brush 90 degrees around face center (0, 0, 32)
    CHECK(tool.applyRotation({0, 0, 32}, {1, 0, 0}, vm::Cd::half_pi()));
    CHECK(brushNode->logicalBounds().min == vm::approx{vm::vec3d{-32, 0, 0}});
    CHECK(brushNode->logicalBounds().max == vm::approx{vm::vec3d{32, 64, 64}});

    tool.commitRotation();
    map.undoCommand();
    CHECK(brushNode->logicalBounds() == originalBounds);

    tool.beginRotation();
    CHECK(tool.applyRotation({0, 0, 32}, {1, 0, 0}, vm::to_radians(15.0)));
    tool.cancelRotation();
    CHECK(brushNode->logicalBounds() == originalBounds);
  }

  SECTION("Rotating around selected vertex, edge, face, and shift-clicked brush face rotates whole brush and preserves component selection")
  {
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode}}});
    selectNodes(map, {brushNode});

    auto& handles = map.nodeHandles();
    const auto originalBounds = brushNode->logicalBounds();

    SECTION("Single vertex selected (V + R): rotates whole brush around vertex and preserves handle")
    {
      auto vertexTool = VertexTool{document};
      REQUIRE(vertexTool.activate());
      auto conn = NotifierConnection{};
      conn += vertexTool.toolHandleSelectionChangedNotifier.connect([&](Tool&) {
        tool.onComponentSelectionChanged(!vertexTool.isNotifyingCommandHandleChange());
      });
      tool.setComponentMode(RotateTool::ComponentMode::Vertex);

      const auto pivotVertex = mdl::VertexHandle{vm::vec3d{0, 0, 0}};
      handles.selectHandle<mdl::VertexHandle>(pivotVertex);
      tool.onComponentSelectionChanged();
      REQUIRE(tool.rotationCenter() == vm::approx{vm::vec3d{0, 0, 0}});

      tool.applyFixedRotation({0, 0, 0}, {0, 0, 1}, vm::Cd::half_pi());

      // Pivot vertex (0,0,0) stays fixed; [0,64]x[0,64]x[0,64] rotates to [-64,0]x[0,64]x[0,64]
      CHECK(brushNode->brush().hasVertex(vm::vec3d{0, 0, 0}));
      CHECK(brushNode->logicalBounds().min == vm::approx{vm::vec3d{-64, 0, 0}});
      CHECK(brushNode->logicalBounds().max == vm::approx{vm::vec3d{0, 64, 64}});
      CHECK(handles.selectedHandleCount<mdl::VertexHandle>() == 1u);
      CHECK(handles.isHandleSelected<mdl::VertexHandle>(pivotVertex));

      // Consecutive rotation keeps swinging around the same vertex
      tool.applyFixedRotation({0, 0, 0}, {0, 0, 1}, vm::Cd::half_pi());
      CHECK(brushNode->logicalBounds().min == vm::approx{vm::vec3d{-64, -64, 0}});
      CHECK(brushNode->logicalBounds().max == vm::approx{vm::vec3d{0, 0, 64}});
      CHECK(handles.isHandleSelected<mdl::VertexHandle>(pivotVertex));

      // Undo twice restores original brush and keeps vertex handle selected
      map.undoCommand();
      CHECK(handles.isHandleSelected<mdl::VertexHandle>(pivotVertex));
      map.undoCommand();
      CHECK(brushNode->logicalBounds() == originalBounds);
      CHECK(handles.isHandleSelected<mdl::VertexHandle>(pivotVertex));

      vertexTool.deactivate();
    }

    SECTION("Single edge selected (E + R): swings brush like a door around edge axis and rotates around perpendicular axis")
    {
      auto edgeTool = EdgeTool{document};
      REQUIRE(edgeTool.activate());
      auto conn = NotifierConnection{};
      conn += edgeTool.toolHandleSelectionChangedNotifier.connect([&](Tool&) {
        tool.onComponentSelectionChanged(!edgeTool.isNotifyingCommandHandleChange());
      });
      tool.setComponentMode(RotateTool::ComponentMode::Edge);

      const auto hingeEdge = mdl::EdgeHandle{vm::segment3d{{0, 0, 0}, {0, 0, 64}}};
      handles.selectHandle<mdl::EdgeHandle>(hingeEdge);
      tool.onComponentSelectionChanged();
      REQUIRE(tool.rotationCenter() == vm::approx{vm::vec3d{0, 0, 32}});

      // Swing +90 deg around edge's own Z axis (door on a hinge)
      tool.applyFixedRotation({0, 0, 32}, {0, 0, 1}, vm::Cd::half_pi());
      CHECK(brushNode->brush().hasVertex(vm::vec3d{0, 0, 0}));
      CHECK(brushNode->brush().hasVertex(vm::vec3d{0, 0, 64}));
      CHECK(brushNode->logicalBounds().min == vm::approx{vm::vec3d{-64, 0, 0}});
      CHECK(brushNode->logicalBounds().max == vm::approx{vm::vec3d{0, 64, 64}});
      CHECK(handles.selectedHandleCount<mdl::EdgeHandle>() == 1u);
      CHECK(handles.isHandleSelected<mdl::EdgeHandle>(hingeEdge));

      // Rotate +90 deg around perpendicular X axis around edge midpoint (0, 0, 32)
      tool.applyFixedRotation({0, 0, 32}, {1, 0, 0}, vm::Cd::half_pi());
      CHECK(handles.selectedHandleCount<mdl::EdgeHandle>() == 1u);
      const auto rotatedEdges =
        mdl::EdgeHandle::getPositions(handles.selectedHandles<mdl::EdgeHandle>());
      REQUIRE(rotatedEdges.size() == 1u);
      CHECK(rotatedEdges.front().center() == vm::approx{vm::vec3d{0, 0, 32}});

      // Undo twice restores original brush and original hinge edge selection
      map.undoCommand();
      map.undoCommand();
      CHECK(brushNode->logicalBounds() == originalBounds);
      CHECK(handles.isHandleSelected<mdl::EdgeHandle>(hingeEdge));

      edgeTool.deactivate();
    }

    SECTION("Single face selected (F + R): 90-degree tilt rotates whole brush around face center and keeps face handle selected")
    {
      auto faceTool = FaceTool{document};
      REQUIRE(faceTool.activate());
      auto conn = NotifierConnection{};
      conn += faceTool.toolHandleSelectionChangedNotifier.connect([&](Tool&) {
        tool.onComponentSelectionChanged(!faceTool.isNotifyingCommandHandleChange());
      });
      tool.setComponentMode(RotateTool::ComponentMode::Face);

      const auto topIndex = brushNode->brush().findFace(vm::vec3d{0, 0, 1});
      REQUIRE(topIndex.has_value());
      const auto origTopPoly = brushNode->brush().face(*topIndex).polygon();
      handles.selectHandle<mdl::FaceHandle>(mdl::FaceHandle{origTopPoly});
      tool.onComponentSelectionChanged();
      REQUIRE(tool.rotationCenter() == vm::approx{vm::vec3d{32, 32, 64}});

      // Drag 90 deg around X tangent axis through top face center (32, 32, 64)
      tool.beginRotation();
      CHECK(tool.applyRotation({32, 32, 64}, {1, 0, 0}, vm::Cd::half_pi()));
      tool.commitRotation();

      CHECK(brushNode->logicalBounds().min == vm::approx{vm::vec3d{0, 32, 32}});
      CHECK(brushNode->logicalBounds().max == vm::approx{vm::vec3d{64, 96, 96}});
      CHECK(handles.selectedHandleCount<mdl::FaceHandle>() == 1u);
      const auto rotatedFaces =
        mdl::FaceHandle::getPositions(handles.selectedHandles<mdl::FaceHandle>());
      REQUIRE(rotatedFaces.size() == 1u);
      CHECK(rotatedFaces.front().center() == vm::approx{vm::vec3d{32, 32, 64}});

      map.undoCommand();
      CHECK(brushNode->logicalBounds() == originalBounds);
      CHECK(handles.isHandleSelected<mdl::FaceHandle>(mdl::FaceHandle{origTopPoly}));

      faceTool.deactivate();
    }

    SECTION("Shift-clicked BrushFace in R-only mode (ComponentMode::None): pivots at face center and rotates owning brush")
    {
      deselectAll(map);
      const auto topIndex = brushNode->brush().findFace(vm::vec3d{0, 0, 1});
      REQUIRE(topIndex.has_value());
      selectBrushFaces(map, {mdl::BrushFaceHandle{brushNode, *topIndex}});
      tool.setComponentMode(RotateTool::ComponentMode::None);

      CHECK(tool.hasTransformTarget());
      CHECK(tool.hasVisibleHandle());
      CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{32, 32, 64}});

      tool.applyFixedRotation({32, 32, 64}, {1, 0, 0}, vm::Cd::half_pi());
      CHECK(brushNode->logicalBounds().min == vm::approx{vm::vec3d{0, 32, 32}});
      CHECK(brushNode->logicalBounds().max == vm::approx{vm::vec3d{64, 96, 96}});
      REQUIRE(map.selection().brushFaces.size() == 1u);
      CHECK(map.selection().brushFaces.front().face().center() == vm::approx{vm::vec3d{32, 32, 64}});
      CHECK(
        map.selection().brushFaces.front().face().boundary().normal
        == vm::approx{vm::vec3d{0, -1, 0}});

      map.undoCommand();
      CHECK(brushNode->logicalBounds() == originalBounds);
      REQUIRE(map.selection().brushFaces.size() == 1u);
      CHECK(
        map.selection().brushFaces.front().face().boundary().normal
        == vm::approx{vm::vec3d{0, 0, 1}});
    }
  }

  SECTION("RotateHandle picking: translate arrows gated and 2D omits view-normal axis")
  {
    auto handleWithArrows = RotateHandle{true};
    auto handleWithoutArrows = RotateHandle{false};
    handleWithArrows.setPosition({0, 0, 0});
    handleWithoutArrows.setPosition({0, 0, 0});

    const auto camPos = vm::vec3f{0.0f, -256.0f, 128.0f};
    const auto cam3D = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      1000.0f,
      gl::Camera::Viewport{0, 0, 1024, 768},
      camPos,
      vm::normalize(vm::vec3f{0.0f, 0.0f, 0.0f} - camPos),
      vm::vec3f{0.0f, 0.0f, 1.0f}};

    const auto radius3D = handleWithArrows.majorHandleRadius(cam3D);
    const auto arrowXPoint = vm::vec3d{1.25 * radius3D, 0.0, 0.0};
    const auto rayX3D =
      vm::ray3d{vm::vec3d{camPos}, vm::normalize(arrowXPoint - vm::vec3d{camPos})};

    const auto hit3D = handleWithArrows.pick3D(rayX3D, cam3D);
    REQUIRE(hit3D.isMatch());
    CHECK(hit3D.target<RotateHandle::HitArea>() == RotateHandle::HitArea::TranslateX);

    // SweepTool uses default RotateHandle (showTranslateArrows = false): no arrows picked
    CHECK_FALSE(handleWithoutArrows.pick3D(rayX3D, cam3D).isMatch());

    // 2D XY view (looking along -Z): picks TranslateX and TranslateY, not TranslateZ
    const auto cam2D = gl::OrthographicCamera{
      1.0f,
      1000.0f,
      gl::Camera::Viewport{0, 0, 1024, 768},
      vm::vec3f{0.0f, 0.0f, 256.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};

    const auto radius2D = handleWithArrows.majorHandleRadius(cam2D);
    const auto rayX2D =
      vm::ray3d{vm::vec3d{1.25 * radius2D, 0.0, 256.0}, vm::vec3d{0.0, 0.0, -1.0}};
    const auto rayY2D =
      vm::ray3d{vm::vec3d{0.0, 1.25 * radius2D, 256.0}, vm::vec3d{0.0, 0.0, -1.0}};
    const auto rayCenter2D =
      vm::ray3d{vm::vec3d{0.0, 0.0, 256.0}, vm::vec3d{0.0, 0.0, -1.0}};

    const auto hitX2D = handleWithArrows.pick2D(rayX2D, cam2D);
    REQUIRE(hitX2D.isMatch());
    CHECK(hitX2D.target<RotateHandle::HitArea>() == RotateHandle::HitArea::TranslateX);

    const auto hitY2D = handleWithArrows.pick2D(rayY2D, cam2D);
    REQUIRE(hitY2D.isMatch());
    CHECK(hitY2D.target<RotateHandle::HitArea>() == RotateHandle::HitArea::TranslateY);

    const auto hitCenter2D = handleWithArrows.pick2D(rayCenter2D, cam2D);
    REQUIRE(hitCenter2D.isMatch());
    CHECK(hitCenter2D.target<RotateHandle::HitArea>() == RotateHandle::HitArea::Center);
  }

  SECTION("Center handle declines drag when a component handle is also hit")
  {
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode}}});
    selectNodes(map, {brushNode});

    auto& handles = map.nodeHandles();
    handles.addHandles<mdl::VertexHandle>(*brushNode);
    handles.selectHandle<mdl::VertexHandle>(mdl::VertexHandle{{0, 0, 0}});
    tool.setComponentMode(RotateTool::ComponentMode::Vertex);
    tool.resetRotationCenter();

    auto controller3D = RotateToolController3D{tool};
    auto controller2D = RotateToolController2D{tool};

    const auto camPos = vm::vec3f{0.0f, -256.0f, 128.0f};
    const auto cam3D = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      1000.0f,
      gl::Camera::Viewport{0, 0, 1024, 768},
      camPos,
      vm::normalize(vm::vec3f{0.0f, 0.0f, 0.0f} - camPos),
      vm::vec3f{0.0f, 0.0f, 1.0f}};
    const auto ray3D =
      vm::ray3d{vm::vec3d{camPos}, vm::normalize(vm::vec3d{0, 0, 0} - vm::vec3d{camPos})};

    const auto cam2D = gl::OrthographicCamera{
      1.0f,
      1000.0f,
      gl::Camera::Viewport{0, 0, 1024, 768},
      vm::vec3f{0.0f, 0.0f, 256.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};
    const auto ray2D = vm::ray3d{vm::vec3d{0.0, 0.0, 256.0}, vm::vec3d{0.0, 0.0, -1.0}};

    const auto makeInputState =
      [](const vm::ray3d& ray, const gl::Camera& camera, mdl::PickResult pickResult) {
        auto inputState = InputState{0.0f, 0.0f};
        inputState.mouseDown(MouseButtons::Left);
        inputState.setPickRequest(PickRequest{ray, camera});
        inputState.setPickResult(std::move(pickResult));
        return inputState;
      };

    const auto makeCenterOnlyPick = []() {
      auto pickResult = mdl::PickResult::byDistance();
      pickResult.addHit(
        mdl::Hit{RotateHandle::HandleHitType, 10.0, vm::vec3d{0, 0, 0}, RotateHandle::HitArea::Center});
      return pickResult;
    };

    // With no component handle hit, dragging the center dot moves the pivot
    CHECK(
      controller3D.acceptMouseDrag(makeInputState(ray3D, cam3D, makeCenterOnlyPick()))
      != nullptr);
    CHECK(
      controller2D.acceptMouseDrag(makeInputState(ray2D, cam2D, makeCenterOnlyPick()))
      != nullptr);

    // With a vertex handle hit at the same spot: plain LMB declines so the vertex moves,
    // while Alt+LMB accepts and moves the pivot vertically in 3D (planar in 2D)
    {
      auto pickWithVertex = makeCenterOnlyPick();
      pickWithVertex.addHit(
        mdl::Hit{mdl::VertexHandle::HandleHitType, 10.0, vm::vec3d{0, 0, 0}, vm::vec3d{0, 0, 0}});
      CHECK(
        controller3D.acceptMouseDrag(makeInputState(ray3D, cam3D, pickWithVertex))
        == nullptr);
      CHECK(
        controller2D.acceptMouseDrag(makeInputState(ray2D, cam2D, pickWithVertex))
        == nullptr);

      auto altInputState3D = makeInputState(ray3D, cam3D, pickWithVertex);
      altInputState3D.setModifierKeys(ModifierKeys::Alt);
      auto tracker3D = controller3D.acceptMouseDrag(altInputState3D);
      REQUIRE(tracker3D != nullptr);

      const auto rayUp3D = vm::ray3d{
        vm::vec3d{camPos}, vm::normalize(vm::vec3d{0, 0, 32} - vm::vec3d{camPos})};
      auto dragUpState = makeInputState(rayUp3D, cam3D, pickWithVertex);
      dragUpState.setModifierKeys(ModifierKeys::Alt);
      CHECK(tracker3D->update(dragUpState));
      tracker3D->end(dragUpState);
      CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{0, 0, 32}});
      CHECK(brushNode->brush().hasVertex({0, 0, 0}));

      tool.resetRotationCenter();

      auto altInputState2D = makeInputState(ray2D, cam2D, pickWithVertex);
      altInputState2D.setModifierKeys(ModifierKeys::Alt);
      CHECK(controller2D.acceptMouseDrag(altInputState2D) != nullptr);

      // Other modifier combinations with Alt still decline
      auto ctrlAltInputState = makeInputState(ray3D, cam3D, pickWithVertex);
      ctrlAltInputState.setModifierKeys(ModifierKeys::CtrlCmd | ModifierKeys::Alt);
      CHECK(controller3D.acceptMouseDrag(ctrlAltInputState) == nullptr);

      auto shiftAltInputState = makeInputState(ray3D, cam3D, pickWithVertex);
      shiftAltInputState.setModifierKeys(ModifierKeys::Shift | ModifierKeys::Alt);
      CHECK(controller3D.acceptMouseDrag(shiftAltInputState) == nullptr);
    }

    // With an edge handle hit: plain LMB declines, Alt+LMB accepts
    {
      auto pickWithEdge = makeCenterOnlyPick();
      pickWithEdge.addHit(mdl::Hit{
        mdl::EdgeHandle::HandleHitType,
        10.0,
        vm::vec3d{0, 0, 0},
        vm::segment3d{{0, 0, 0}, {64, 0, 0}}});
      CHECK(
        controller3D.acceptMouseDrag(makeInputState(ray3D, cam3D, pickWithEdge))
        == nullptr);
      CHECK(
        controller2D.acceptMouseDrag(makeInputState(ray2D, cam2D, pickWithEdge))
        == nullptr);

      auto altEdge3D = makeInputState(ray3D, cam3D, pickWithEdge);
      altEdge3D.setModifierKeys(ModifierKeys::Alt);
      CHECK(controller3D.acceptMouseDrag(altEdge3D) != nullptr);

      auto altEdge2D = makeInputState(ray2D, cam2D, pickWithEdge);
      altEdge2D.setModifierKeys(ModifierKeys::Alt);
      CHECK(controller2D.acceptMouseDrag(altEdge2D) != nullptr);
    }

    // With a face handle hit: plain LMB declines, Alt+LMB accepts
    {
      const auto topIndex = brushNode->brush().findFace(vm::vec3d{0, 0, 1});
      REQUIRE(topIndex);
      auto pickWithFace = makeCenterOnlyPick();
      pickWithFace.addHit(mdl::Hit{
        mdl::FaceHandle::HandleHitType,
        10.0,
        vm::vec3d{0, 0, 0},
        brushNode->brush().face(*topIndex).polygon()});
      CHECK(
        controller3D.acceptMouseDrag(makeInputState(ray3D, cam3D, pickWithFace))
        == nullptr);
      CHECK(
        controller2D.acceptMouseDrag(makeInputState(ray2D, cam2D, pickWithFace))
        == nullptr);

      auto altFace3D = makeInputState(ray3D, cam3D, pickWithFace);
      altFace3D.setModifierKeys(ModifierKeys::Alt);
      CHECK(controller3D.acceptMouseDrag(altFace3D) != nullptr);

      auto altFace2D = makeInputState(ray2D, cam2D, pickWithFace);
      altFace2D.setModifierKeys(ModifierKeys::Alt);
      CHECK(controller2D.acceptMouseDrag(altFace2D) != nullptr);
    }
  }

  SECTION("Lazy center of mass defers computation across growing selections and transactions")
  {
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brush1 = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {10, 10, 10}}, "material")
      | kdl::value()};
    auto* brush2 = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{100, 0, 0}, {120, 20, 20}}, "material")
      | kdl::value()};
    auto* brush3 = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{200, 0, 0}, {210, 10, 10}}, "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brush1, brush2, brush3}}});

    auto centerNotifyCount = 0;
    auto conn = NotifierConnection{};
    conn += tool.rotationCenterDidChangeNotifier.connect(
      [&](const auto&) { ++centerNotifyCount; });

    // Growing selection one brush at a time marks dirty without computing CoM eagerly
    selectNodes(map, {brush1});
    CHECK(tool.hasPendingCenterUpdate());
    CHECK(centerNotifyCount == 0);

    selectNodes(map, {brush2});
    CHECK(tool.hasPendingCenterUpdate());
    CHECK(centerNotifyCount == 0);

    selectNodes(map, {brush3});
    CHECK(tool.hasPendingCenterUpdate());
    CHECK(centerNotifyCount == 0);

    // Resolving when the widget needs the handle computes CoM once and notifies once
    (void)tool.handle();
    CHECK_FALSE(tool.hasPendingCenterUpdate());
    CHECK(centerNotifyCount == 1);
    // vol(brush1)=1000 at (5,5,5), vol(brush2)=8000 at (110,10,10), vol(brush3)=1000 at (205,5,5)
    CHECK(tool.rotationCenter() == vm::approx{map.grid().snap(vm::vec3d{109.0, 9.0, 9.0})});

    // During an external paint-select transaction, controller pick skips handle recomputation
    auto controller3D = RotateToolController3D{tool};
    const auto camPos = vm::vec3f{0.0f, -256.0f, 128.0f};
    const auto cam3D = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      1000.0f,
      gl::Camera::Viewport{0, 0, 1024, 768},
      camPos,
      vm::normalize(vm::vec3f{0.0f, 0.0f, 0.0f} - camPos),
      vm::vec3f{0.0f, 0.0f, 1.0f}};
    auto pickInputState = InputState{0.0f, 0.0f};
    pickInputState.setPickRequest(PickRequest{
      vm::ray3d{vm::vec3d{camPos}, vm::normalize(vm::vec3d{5, 5, 5} - vm::vec3d{camPos})},
      cam3D});

    map.startTransaction("Drag Select Objects", mdl::TransactionScope::LongRunning);
    deselectAll(map);
    selectNodes(map, {brush1});
    CHECK(tool.isExternalTransactionActive());
    CHECK(tool.hasPendingCenterUpdate());

    auto pickResult = mdl::PickResult::byDistance();
    static_cast<ToolController&>(controller3D).pick(pickInputState, pickResult);
    CHECK(pickResult.empty());
    CHECK(tool.hasPendingCenterUpdate());
    CHECK(centerNotifyCount == 1);

    selectNodes(map, {brush2});
    CHECK(tool.hasPendingCenterUpdate());
    CHECK(centerNotifyCount == 1);
    map.commitTransaction();

    CHECK_FALSE(tool.isExternalTransactionActive());
    (void)tool.handle();
    CHECK_FALSE(tool.hasPendingCenterUpdate());
    CHECK(centerNotifyCount == 2);
    CHECK(
      tool.rotationCenter()
      == vm::approx{map.grid().snap(vm::vec3d{885.0 / 9.0, 85.0 / 9.0, 85.0 / 9.0})});

    // When deactivated, selection changes do not mark dirty or compute CoM
    tool.deactivate();
    selectNodes(map, {brush3});
    CHECK_FALSE(tool.hasPendingCenterUpdate());
    CHECK(centerNotifyCount == 2);
  }

  SECTION("Group, entity, and patch selection changes, grouped brush CoM, and undo recenter")
  {
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    auto* brushGroup = new mdl::GroupNode{mdl::Group{"brush_group"}};
    brushGroup->addChild(new mdl::BrushNode{
      builder.createBrush(
        std::vector<vm::vec3d>{{0, 0, 0}, {60, 0, 0}, {0, 60, 0}, {0, 0, 60}},
        "material")
      | kdl::value()});

    auto* mixedGroup = new mdl::GroupNode{mdl::Group{"mixed_group"}};
    mixedGroup->addChild(new mdl::BrushNode{
      builder.createBrush(
        std::vector<vm::vec3d>{{0, 0, 0}, {60, 0, 0}, {0, 60, 0}, {0, 0, 60}},
        "material")
      | kdl::value()});
    auto groupPointEntity = mdl::Entity{};
    groupPointEntity.setOrigin(vm::vec3d{128, 128, 128});
    mixedGroup->addChild(new mdl::EntityNode{std::move(groupPointEntity)});

    auto entity1 = mdl::Entity{};
    entity1.setOrigin(vm::vec3d{8, 16, 32});
    auto* entityNode1 = new mdl::EntityNode{std::move(entity1)};

    auto entity2 = mdl::Entity{};
    entity2.setOrigin(vm::vec3d{64, 96, 128});
    auto* entityNode2 = new mdl::EntityNode{std::move(entity2)};

    auto* patchNode = mdl::createPatchNode("material");
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value()};

    addNodes(
      map,
      {{&parentForNodes(map),
        {brushGroup, mixedGroup, entityNode1, entityNode2, patchNode, brushNode}}});

    // Grouped brushes-only selection uses volumetric center of mass
    selectNodes(map, {brushGroup});
    CHECK(tool.rotationCenter() == vm::approx{map.grid().snap(vm::vec3d{15, 15, 15})});

    // Group containing a brush AND a point entity falls back to snapped bounds center
    deselectAll(map);
    selectNodes(map, {mixedGroup});
    CHECK(tool.rotationCenter() == map.grid().snap(map.selectionBounds()->center()));
    CHECK_FALSE(tool.rotationCenter() == vm::approx{map.grid().snap(vm::vec3d{15, 15, 15})});

    // Switching selection between entities and patches moves the widget without manual reset
    deselectAll(map);
    selectNodes(map, {entityNode1});
    CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{8, 16, 32}});

    deselectAll(map);
    selectNodes(map, {entityNode2});
    CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{64, 96, 128}});

    deselectAll(map);
    selectNodes(map, {patchNode});
    const auto initialPatchCenter = map.grid().snap(map.selectionBounds()->center());
    CHECK(tool.rotationCenter() == vm::approx{initialPatchCenter});

    // Translating a PatchNode and undoing recenters the widget
    tool.beginTranslate();
    CHECK(tool.applyTranslate({128, 0, 0}) == DragStatus::Continue);
    tool.commitTranslate();
    CHECK(tool.rotationCenter() == vm::approx{initialPatchCenter + vm::vec3d{128, 0, 0}});
    map.undoCommand();
    CHECK(tool.rotationCenter() == vm::approx{initialPatchCenter});

    // Translating an EntityNode and undoing recenters the widget
    deselectAll(map);
    selectNodes(map, {entityNode1});
    CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{8, 16, 32}});
    tool.beginTranslate();
    CHECK(tool.applyTranslate({128, 0, 0}) == DragStatus::Continue);
    tool.commitTranslate();
    CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{136, 16, 32}});
    map.undoCommand();
    CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{8, 16, 32}});

    // Translating a GroupNode and undoing recenters the widget
    deselectAll(map);
    selectNodes(map, {brushGroup});
    CHECK(tool.rotationCenter() == vm::approx{map.grid().snap(vm::vec3d{15, 15, 15})});
    tool.beginTranslate();
    CHECK(tool.applyTranslate({128, 0, 0}) == DragStatus::Continue);
    tool.commitTranslate();
    CHECK(tool.rotationCenter() == vm::approx{map.grid().snap(vm::vec3d{143, 15, 15})});
    map.undoCommand();
    CHECK(tool.rotationCenter() == vm::approx{map.grid().snap(vm::vec3d{15, 15, 15})});

    // Manual hinge pivot: preserved on rotate+undo, recentered on translate+undo
    deselectAll(map);
    selectNodes(map, {brushNode});
    tool.setRotationCenter({0, 0, 0});

    tool.beginRotation();
    CHECK(tool.applyRotation({0, 0, 0}, {0, 0, 1}, vm::to_radians(15.0)));
    tool.commitRotation();
    map.undoCommand();
    CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{0, 0, 0}});

    tool.beginTranslate();
    CHECK(tool.applyTranslate({128, 0, 0}) == DragStatus::Continue);
    tool.commitTranslate();
    CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{128, 0, 0}});
    map.undoCommand();
    CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{32, 32, 32}});
  }

  SECTION("applyFixedRotation uses compact undo and ScopedBusy above threshold")
  {
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 32, 16}}, "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode}}});
    selectNodes(map, {brushNode});

    const auto originalBounds = brushNode->logicalBounds();
    const auto previousThreshold = pref(Preferences::PictureDragThreshold);
    struct RestoreThreshold
    {
      int value;
      ~RestoreThreshold() { setPref(Preferences::PictureDragThreshold, value); }
    } restoreThreshold{previousThreshold};

    auto busyTransitions = std::vector<bool>{};
    auto conn = NotifierConnection{};
    conn += document.busyStateDidChangeNotifier.connect(
      [&](const bool busy) { busyTransitions.push_back(busy); });

    // Above threshold: compact undo + ScopedBusy
    setPref(Preferences::PictureDragThreshold, 0);
    tool.applyFixedRotation({32, 16, 8}, {0, 0, 1}, vm::Cd::half_pi());

    CHECK(busyTransitions == std::vector<bool>{true, false});
    const auto rotatedBounds = vm::bbox3d{{16, -16, 0}, {48, 48, 16}};
    CHECK(brushNode->logicalBounds().min == vm::approx{rotatedBounds.min});
    CHECK(brushNode->logicalBounds().max == vm::approx{rotatedBounds.max});

    map.undoCommand();
    CHECK(brushNode->logicalBounds().min == vm::approx{originalBounds.min});
    CHECK(brushNode->logicalBounds().max == vm::approx{originalBounds.max});

    map.redoCommand();
    CHECK(brushNode->logicalBounds().min == vm::approx{rotatedBounds.min});
    CHECK(brushNode->logicalBounds().max == vm::approx{rotatedBounds.max});

    // Below threshold: ScopedBusy is not triggered
    busyTransitions.clear();
    setPref(Preferences::PictureDragThreshold, 10);
    tool.applyFixedRotation({32, 16, 8}, {0, 0, 1}, -vm::Cd::half_pi());
    CHECK(busyTransitions.empty());
    CHECK(brushNode->logicalBounds().min == vm::approx{originalBounds.min});
    CHECK(brushNode->logicalBounds().max == vm::approx{originalBounds.max});
  }

  SECTION("Direct VertexTool drag updates RotateTool center and hides widget during external transaction")
  {
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode}}});
    selectNodes(map, {brushNode});

    auto vertexTool = VertexTool{document};
    REQUIRE(vertexTool.activate());
    auto conn = NotifierConnection{};
    conn += vertexTool.toolHandleSelectionChangedNotifier.connect([&](Tool&) {
      tool.onComponentSelectionChanged(!vertexTool.isNotifyingCommandHandleChange());
    });
    tool.setComponentMode(RotateTool::ComponentMode::Vertex);

    const auto corner = mdl::VertexHandle{vm::vec3d{64, 64, 64}};
    const auto hit =
      mdl::Hit{mdl::VertexHandle::HandleHitType, 0.0, corner.position, corner};
    REQUIRE(vertexTool.select({hit}, false));
    CHECK(tool.hasVisibleHandle());
    CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{64, 64, 64}});
    CHECK_FALSE(tool.isExternalTransactionActive());

    REQUIRE(vertexTool.startMove({hit}));
    CHECK(tool.isExternalTransactionActive());
    CHECK(vertexTool.move(vm::vec3d{16, 0, 0}) == VertexTool::MoveResult::Continue);
    vertexTool.endMove();

    CHECK_FALSE(tool.isExternalTransactionActive());
    CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{80, 64, 64}});

    vertexTool.deactivate();
  }

  SECTION("commitRotation and commitTranslate mark default pivot dirty and report used center")
  {
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* tetraNode = new mdl::BrushNode{
      builder.createBrush(
        std::vector<vm::vec3d>{{0, 0, 0}, {60, 0, 0}, {0, 60, 0}, {0, 0, 60}},
        "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {tetraNode}}});
    selectNodes(map, {tetraNode});

    auto usedCenters = std::vector<vm::vec3d>{};
    auto conn = NotifierConnection{};
    conn += tool.rotationCenterWasUsedNotifier.connect(
      [&](const auto& c) { usedCenters.push_back(c); });

    const auto wasSnapping = map.grid().snap();
    struct RestoreSnap
    {
      mdl::Grid& grid;
      bool snap;
      ~RestoreSnap()
      {
        if (grid.snap() != snap)
        {
          grid.toggleSnap();
        }
      }
    } restoreSnap{map.grid(), wasSnapping};

    if (map.grid().snap())
    {
      map.grid().toggleSnap();
    }
    tool.resetRotationCenter();
    REQUIRE(tool.rotationCenter() == vm::approx{vm::vec3d{15, 15, 15}});

    tool.beginRotation();
    CHECK(tool.applyRotation({15, 15, 15}, {0, 0, 1}, vm::Cd::half_pi()));
    tool.commitRotation();

    REQUIRE(usedCenters.size() == 1u);
    CHECK(usedCenters.front() == vm::approx{vm::vec3d{15, 15, 15}});
    CHECK(tool.hasPendingCenterUpdate());
    CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{15, 15, 15}});

    tool.beginTranslate();
    CHECK(tool.applyTranslate({10, 0, 0}) == DragStatus::Continue);
    tool.commitTranslate();

    CHECK(tool.hasPendingCenterUpdate());
    CHECK(tool.rotationCenter() == vm::approx{vm::vec3d{25, 15, 15}});
  }

  SECTION("RotateToolController3D drag trackers do not require per-move pick results")
  {
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode}}});
    selectNodes(map, {brushNode});
    tool.resetRotationCenter();

    auto controller3D = RotateToolController3D{tool};
    const auto camPos = vm::vec3f{0.0f, -256.0f, 128.0f};
    const auto cam3D = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      1000.0f,
      gl::Camera::Viewport{0, 0, 1024, 768},
      camPos,
      vm::normalize(vm::vec3f{32.0f, 32.0f, 32.0f} - camPos),
      vm::vec3f{0.0f, 0.0f, 1.0f}};
    const auto ray3D = vm::ray3d{
      vm::vec3d{camPos}, vm::normalize(vm::vec3d{32, 32, 32} - vm::vec3d{camPos})};

    const auto makeState = [&](const RotateHandle::HitArea area, const vm::vec3d& hitPt) {
      auto inputState = InputState{0.0f, 0.0f};
      inputState.mouseDown(MouseButtons::Left);
      inputState.setPickRequest(PickRequest{ray3D, cam3D});
      auto pickResult = mdl::PickResult::byDistance();
      pickResult.addHit(mdl::Hit{RotateHandle::HandleHitType, 10.0, hitPt, area});
      inputState.setPickResult(std::move(pickResult));
      return inputState;
    };

    for (const auto& [area, hitPt] : std::vector<std::pair<RotateHandle::HitArea, vm::vec3d>>{
           {RotateHandle::HitArea::Center, {32, 32, 32}},
           {RotateHandle::HitArea::ZAxis, {48, 32, 32}},
           {RotateHandle::HitArea::TranslateX, {64, 32, 32}},
         })
    {
      auto tracker = controller3D.acceptMouseDrag(makeState(area, hitPt));
      REQUIRE(tracker != nullptr);
      CHECK_FALSE(tracker->needsPickResult());
      tracker->cancel();
    }
  }

  SECTION("Consecutive collated fixed rotations in V+R preserve handles cleanly across Undo and Redo")
  {
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode}}});
    selectNodes(map, {brushNode});

    auto vertexTool = VertexTool{document};
    REQUIRE(vertexTool.activate());
    tool.setComponentMode(RotateTool::ComponentMode::Vertex);

    const auto pivot = vm::vec3d{0, 0, 0};
    const auto selectedV = vm::vec3d{64, 0, 0};
    map.nodeHandles().selectHandles<mdl::VertexHandle>(
      std::vector{mdl::VertexHandle{selectedV}});
    tool.setRotationCenter(pivot);
    REQUIRE(map.nodeHandles().selectedHandles<mdl::VertexHandle>().size() == 1u);

    // Two consecutive 90 deg rotations around pivot with collation enabled -> one undo step (180 deg)
    map.setIsCommandCollationEnabled(true);
    tool.applyFixedRotation(pivot, vm::vec3d{0, 0, 1}, vm::Cd::half_pi());
    tool.applyFixedRotation(pivot, vm::vec3d{0, 0, 1}, vm::Cd::half_pi());

    const auto afterTwo =
      mdl::VertexHandle::getPositions(map.nodeHandles().selectedHandles<mdl::VertexHandle>());
    REQUIRE(afterTwo.size() == 1u);
    CHECK(vm::is_equal(afterTwo.front(), vm::vec3d{-64, 0, 0}, 1e-3));

    // Undo restores original vertex handle at (64, 0, 0)
    map.undoCommand();
    const auto afterUndo =
      mdl::VertexHandle::getPositions(map.nodeHandles().selectedHandles<mdl::VertexHandle>());
    REQUIRE(afterUndo.size() == 1u);
    CHECK(vm::is_equal(afterUndo.front(), selectedV, 1e-3));

    // Redo restores final composed vertex handle at (-64, 0, 0)
    map.redoCommand();
    const auto afterRedo =
      mdl::VertexHandle::getPositions(map.nodeHandles().selectedHandles<mdl::VertexHandle>());
    REQUIRE(afterRedo.size() == 1u);
    CHECK(vm::is_equal(afterRedo.front(), vm::vec3d{-64, 0, 0}, 1e-3));

    vertexTool.deactivate();
  }
}


} // namespace tb::ui

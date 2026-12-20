/*
 Copyright (C) 2024 Kristian Duske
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

#include "gl/Camera.h"
#include "gl/PerspectiveCamera.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityNode.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_CopyPaste.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/NodeContents.h"
#include "mdl/PasteType.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/TestUtils.h"
#include "mdl/WorldNode.h"
#include "ui/ClipTool.h"
#include "ui/ClipToolController.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"

#include "kd/result.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

gl::PerspectiveCamera perspectiveCameraFor(const vm::ray3d& pickRay)
{
  const auto viewport = gl::Camera::Viewport{0, 0, 1920, 1080};
  const auto direction = vm::vec3f{vm::normalize(pickRay.direction)};
  const auto up = vm::abs(direction.z()) < 0.9f ? vm::vec3f{0, 0, 1} : vm::vec3f{0, 1, 0};
  return gl::PerspectiveCamera{
    90.0f, 1.0f, 8000.0f, viewport, vm::vec3f{pickRay.origin}, direction, up};
}

} // namespace

TEST_CASE("ClipTool")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();

  SECTION("Clipped brushes get new link IDs")
  {
    // https://github.com/TrenchBroom/TrenchBroom/issues/4461
    const auto data = R"(// entity 0
{
"mapversion" "220"
"wad" ""
"classname" "worldspawn"
// brush 0
{
( -64 -64 -16 ) ( -64 -63 -16 ) ( -64 -64 -15 ) __TB_empty [ 0 -1 0 0 ] [ 0 0 -1 0 ] 0 1 1
( -64 -64 -16 ) ( -64 -64 -15 ) ( -63 -64 -16 ) __TB_empty [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 1 1
( -64 -64 -16 ) ( -63 -64 -16 ) ( -64 -63 -16 ) __TB_empty [ -1 0 0 0 ] [ 0 -1 0 0 ] 0 1 1
( 64 64 16 ) ( 64 65 16 ) ( 65 64 16 ) __TB_empty [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 1 1
( 64 64 16 ) ( 65 64 16 ) ( 64 64 17 ) __TB_empty [ -1 0 0 0 ] [ 0 0 -1 0 ] 0 1 1
( 64 64 16 ) ( 64 64 17 ) ( 64 65 16 ) __TB_empty [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 1 1
}
}
)";
    REQUIRE(paste(map, data) == mdl::PasteType::Node);

    const auto* defaultLayer = map.worldNode().defaultLayer();

    const auto* originalBrushNode =
      dynamic_cast<const mdl::BrushNode*>(defaultLayer->children().front());
    REQUIRE(originalBrushNode);

    const auto originalLinkId = originalBrushNode->linkId();

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());

    tool.addPoint(vm::vec3d{0, 16, 16}, {});
    tool.addPoint(vm::vec3d{0, -16, 16}, {});
    tool.addPoint(vm::vec3d{0, -64, 0}, {});

    REQUIRE(tool.canClip());
    tool.toggleSide();
    tool.performClip();

    REQUIRE(defaultLayer->childCount() == 2);
    const auto* clippedBrushNode1 =
      dynamic_cast<const mdl::BrushNode*>(defaultLayer->children().front());
    const auto* clippedBrushNode2 =
      dynamic_cast<const mdl::BrushNode*>(defaultLayer->children().back());

    REQUIRE(clippedBrushNode1);
    REQUIRE(clippedBrushNode2);

    CHECK(clippedBrushNode1->linkId() != originalLinkId);
    CHECK(clippedBrushNode2->linkId() != originalLinkId);
    CHECK(clippedBrushNode1->linkId() != clippedBrushNode2->linkId());
  }

  SECTION("hasBrushes")
  {
    auto tool = ClipTool{document};
    CHECK(!tool.hasBrushes());

    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{16.0}, "material") | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {brushNode}}});
    mdl::selectNodes(map, {brushNode});

    CHECK(tool.hasBrushes());
  }

  SECTION("defaultClipPointPos")
  {
    auto tool = ClipTool{document};
    CHECK(!tool.defaultClipPointPos().has_value());

    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{16.0}, "material") | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {brushNode}}});
    mdl::selectNodes(map, {brushNode});

    CHECK(tool.defaultClipPointPos() == vm::vec3d{0, 0, 0});
  }

  SECTION("adding and removing points")
  {
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{16.0}, "material") | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {brushNode}}});
    mdl::selectNodes(map, {brushNode});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());

    CHECK(!tool.hasPoints());
    CHECK(!tool.canRemoveLastPoint());
    CHECK(!tool.removeLastPoint());
    CHECK(tool.canAddPoint({0, 0, 0}));

    tool.addPoint(vm::vec3d{-16, -16, 16}, {});
    CHECK(tool.hasPoints());
    CHECK(tool.canRemoveLastPoint());
    // adding the same point again is rejected
    CHECK(!tool.canAddPoint(vm::vec3d{-16, -16, 16}));

    tool.addPoint(vm::vec3d{16, -16, 16}, {});
    // a third point that is colinear with the first two is rejected
    CHECK(!tool.canAddPoint(vm::vec3d{0, -16, 16}));
    CHECK(!tool.canClip());

    tool.addPoint(vm::vec3d{16, 16, 16}, {});
    CHECK(tool.canClip());

    CHECK(tool.removeLastPoint());
    CHECK(!tool.canClip());
    CHECK(tool.hasPoints());

    CHECK(tool.removeLastPoint());
    CHECK(tool.removeLastPoint());
    CHECK(!tool.hasPoints());
    CHECK(!tool.canRemoveLastPoint());
  }

  SECTION("dragging a point")
  {
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{16.0}, "material") | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {brushNode}}});
    mdl::selectNodes(map, {brushNode});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());

    constexpr auto point0 = vm::vec3d{-16, -16, 16};
    constexpr auto point1 = vm::vec3d{16, -16, 16};
    tool.addPoint(point0, {});
    tool.addPoint(point1, {});

    const auto pick = [&](const vm::vec3d& at) {
      const auto pickRay = vm::ray3d{at + vm::vec3d{0, 0, 100}, {0, 0, -1}};
      auto pickResult = mdl::PickResult{};
      tool.pick(pickRay, perspectiveCameraFor(pickRay), pickResult);
      return pickResult;
    };

    auto pickResult = pick(point0);
    REQUIRE(pickResult.all().size() == 1);
    REQUIRE(pickResult.all().front().target<size_t>() == 0u);

    SECTION("dragging moves the point")
    {
      const auto handleAndHitPoint = tool.beginDragPoint(pickResult);
      REQUIRE(handleAndHitPoint);
      CHECK(std::get<0>(*handleAndHitPoint) == point0);

      constexpr auto newPos = vm::vec3d{-16, 16, 16};
      CHECK(tool.dragPoint(newPos, {}));
      tool.endDragPoint();

      // the point moved: picking at the old position no longer hits index 0,
      // picking at the new position does
      CHECK(pick(point0).empty());
      const auto afterDrag = pick(newPos);
      REQUIRE(afterDrag.all().size() == 1);
      CHECK(afterDrag.all().front().target<size_t>() == 0u);
    }

    SECTION("dragging onto another point is rejected")
    {
      REQUIRE(tool.beginDragPoint(pickResult));
      CHECK(!tool.dragPoint(point1, {}));
      tool.endDragPoint();

      // the point did not move
      REQUIRE(pick(point0).all().size() == 1);
    }

    SECTION("cancelling a drag restores the original position")
    {
      REQUIRE(tool.beginDragPoint(pickResult));
      CHECK(tool.dragPoint(vm::vec3d{-16, 16, 16}, {}));
      tool.cancelDragPoint();

      REQUIRE(pick(point0).all().size() == 1);
    }

    SECTION("beginDragLastPoint targets the most recently added point")
    {
      const auto lastPointPick = pick(point1);
      REQUIRE(lastPointPick.all().size() == 1);
      REQUIRE(lastPointPick.all().front().target<size_t>() == 1u);

      tool.beginDragLastPoint();
      CHECK(tool.dragPoint(vm::vec3d{16, 16, 16}, {}));
      tool.endDragPoint();

      CHECK(pick(point1).empty());
    }
  }

  SECTION("setFace and reset")
  {
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{16.0}, "material") | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {brushNode}}});
    mdl::selectNodes(map, {brushNode});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());

    CHECK(!tool.reset());
    CHECK(!tool.canClip());

    tool.setFace(mdl::BrushFaceHandle{brushNode, 0});
    CHECK(tool.canClip());

    // a face clip has no draggable points of its own
    CHECK(!tool.hasPoints());
    CHECK(!tool.canAddPoint({0, 0, 0}));
    CHECK(!tool.canRemoveLastPoint());
    CHECK(!tool.removeLastPoint());

    auto pickResult = mdl::PickResult{};
    tool.pick(
      vm::ray3d{{0, 0, 100}, {0, 0, -1}},
      perspectiveCameraFor({{0, 0, 100}, {0, 0, -1}}),
      pickResult);
    CHECK(pickResult.empty());
    CHECK(!tool.beginDragPoint(pickResult));

    CHECK(tool.reset());
    CHECK(!tool.canClip());
  }

  SECTION("deactivating clears the strategy")
  {
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{16.0}, "material") | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {brushNode}}});
    mdl::selectNodes(map, {brushNode});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());

    tool.addPoint(vm::vec3d{-16, -16, 16}, {});
    REQUIRE(tool.hasPoints());

    CHECK(tool.deactivate());
    CHECK(!tool.hasPoints());
  }

  SECTION("activation can arm with empty or non-brush selection without placing clip points")
  {
    auto tool = ClipTool{document};
    CHECK(tool.activate());
    CHECK_FALSE(tool.hasPoints());
    CHECK_FALSE(tool.canClip());
    CHECK_FALSE(tool.canAddPoint(vm::vec3d{0, 0, 0}));
    CHECK(tool.interactionPolicy().emptyDrag == EmptySpaceDragPolicy::BrushMarquee);
    CHECK(tool.deactivate());

    auto* entityNode = new mdl::EntityNode{mdl::Entity{}};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {entityNode}}});
    mdl::selectNodes(map, {entityNode});

    auto toolWithEntitySelected = ClipTool{document};
    CHECK(toolWithEntitySelected.activate());
    CHECK_FALSE(toolWithEntitySelected.hasPoints());
    CHECK_FALSE(toolWithEntitySelected.canAddPoint(vm::vec3d{0, 0, 0}));
    CHECK(
      toolWithEntitySelected.interactionPolicy().emptyDrag
      == EmptySpaceDragPolicy::BrushMarquee);
    CHECK(toolWithEntitySelected.deactivate());
  }

  SECTION("performClip on mixed brush + entity + closed group preserves entity and group")
  {
    auto* defaultLayer = map.worldNode().defaultLayer();
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-32, -32, 0}, {32, 32, 64}}, "stone")
      | kdl::value()};
    auto* light = new mdl::EntityNode{mdl::Entity{{{"classname", "light"}}}};
    auto* group = new mdl::GroupNode{mdl::Group{"ClosedGroup"}};
    auto* groupBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{128, 0, 0}, {160, 32, 32}}, "stone")
      | kdl::value()};
    group->addChild(groupBrush);

    mdl::addNodes(map, {{defaultLayer, {brush, light, group}}});
    mdl::selectNodes(map, {brush, light, group});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());
    CHECK(tool.interactionPolicy().emptyDrag == EmptySpaceDragPolicy::ToolHandled);

    tool.addPoint(vm::vec3d{0, 16, 16}, {});
    tool.addPoint(vm::vec3d{0, -16, 16}, {});
    tool.addPoint(vm::vec3d{0, -64, 0}, {});
    REQUIRE(tool.canClip());
    tool.performClip();

    // Entity and closed group must survive intact and remain in the layer
    CHECK(light->parent() == defaultLayer);
    CHECK(group->parent() == defaultLayer);
    CHECK(group->childCount() == 1u);
    CHECK(defaultLayer->childCount() == 3u); // 1 clipped brush + light + group
    CHECK(tool.deactivate());
  }

  SECTION("ClipTool clips Bezier patches (strip U/V, diagonal, mixed brush+patch, Both + Undo)")
  {
    auto makeFlatPatch = [](const vm::vec3d& origin, const double sx, const double sy) {
      std::vector<mdl::BezierPatch::Point> pts;
      pts.reserve(9u);
      for (size_t r = 0u; r < 3u; ++r)
      {
        const double v = static_cast<double>(r) * 0.5;
        for (size_t c = 0u; c < 3u; ++c)
        {
          const double u = static_cast<double>(c) * 0.5;
          pts.push_back(mdl::BezierPatch::Point{
            origin.x() + u * sx, origin.y() + v * sy, origin.z(), u, v});
        }
      }
      return mdl::BezierPatch{3u, 3u, std::move(pts), "patch_mat"};
    };

    // 1. Direct unit tests for mdl::clipPatchByPlane: U strip, V strip, diagonal 1 & 3 corners
    const auto flat = makeFlatPatch({0, 0, 0}, 64.0, 64.0);
    {
      // Cut at x = 32 keeping x <= 32
      const auto planeX = vm::plane3d{vm::vec3d{32, 0, 0}, vm::vec3d{1, 0, 0}};
      const auto frontPieces = mdl::clipPatchByPlane(flat, planeX);
      const auto backPieces = mdl::clipPatchByPlane(flat, planeX.flip());
      REQUIRE(frontPieces.size() == 1u);
      REQUIRE(backPieces.size() == 1u);
      CHECK(frontPieces[0].bounds().min.x() == Catch::Approx(0.0).margin(1e-2));
      CHECK(frontPieces[0].bounds().max.x() == Catch::Approx(32.0).margin(1e-2));
      CHECK(backPieces[0].bounds().min.x() == Catch::Approx(32.0).margin(1e-2));
      CHECK(backPieces[0].bounds().max.x() == Catch::Approx(64.0).margin(1e-2));
      CHECK(frontPieces[0].materialName() == "patch_mat");
      // Cut edge lies flush on x = 32 with preserved U = 0.5
      CHECK(frontPieces[0].evaluateAt(1.0, 0.5)[0] == Catch::Approx(32.0).margin(1e-2));
      CHECK(frontPieces[0].evaluateAt(1.0, 0.5)[3] == Catch::Approx(0.5).margin(1e-2));
    }
    {
      // Diagonal cut x + y = 32: 1-corner triangle on front (x+y <= 32), 3-corner 2-quad on back
      const auto n = vm::normalize(vm::vec3d{1, 1, 0});
      const auto diagPlane = vm::plane3d{vm::vec3d{32, 0, 0}, n};
      const auto triPieces = mdl::clipPatchByPlane(flat, diagPlane);
      const auto pentPieces = mdl::clipPatchByPlane(flat, diagPlane.flip());
      REQUIRE(triPieces.size() == 1u);
      REQUIRE(pentPieces.size() == 2u);
      CHECK(
        std::abs(diagPlane.point_distance(triPieces[0].evaluateAt(0.5, 1.0).xyz()))
        < 1e-2);
    }

    // 2. ClipTool on a PatchNode only: hasGeometry() == true, hasBrushes() == false, Both + Undo
    auto* patchNode = new mdl::PatchNode{makeFlatPatch({-32, -32, 0}, 64.0, 64.0)};
    auto* defaultLayer = map.worldNode().defaultLayer();
    mdl::addNodes(map, {{defaultLayer, {patchNode}}});
    mdl::selectNodes(map, {patchNode});

    auto tool = ClipTool{document};
    CHECK_FALSE(tool.hasBrushes());
    CHECK(tool.hasGeometry());
    REQUIRE(tool.activate());

    tool.addPoint(vm::vec3d{0, 16, 16}, {});
    tool.addPoint(vm::vec3d{0, -16, 16}, {});
    tool.addPoint(vm::vec3d{0, -64, 0}, {});
    REQUIRE(tool.canClip());
    tool.toggleSide(); // Front -> Both
    tool.performClip();

    REQUIRE(defaultLayer->childCount() == 2u);
    CHECK(map.selection().patches.size() == 2u);

    // Undo restores the single original patch
    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    REQUIRE(defaultLayer->childCount() == 1u);
    CHECK(map.selection().patches.size() == 1u);

    // 3. Mixed BrushNode + PatchNode selection clips both together in one undoable commit
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-32, -32, 16}, {32, 32, 48}}, "stone")
      | kdl::value()};
    mdl::addNodes(map, {{defaultLayer, {brushNode}}});
    mdl::selectNodes(map, {brushNode});
    CHECK(tool.hasBrushes());
    CHECK(tool.hasGeometry());

    tool.addPoint(vm::vec3d{0, 16, 16}, {});
    tool.addPoint(vm::vec3d{0, -16, 16}, {});
    tool.addPoint(vm::vec3d{0, -64, 0}, {});
    REQUIRE(tool.canClip());
    tool.performClip(); // still on Both -> 2 brushes + 2 patches = 4 nodes
    CHECK(defaultLayer->childCount() == 4u);
    CHECK(map.selection().brushes.size() == 2u);
    CHECK(map.selection().patches.size() == 2u);
  }

  SECTION("3-pt Clip -> closePolygon -> 3-pt Polygon2D -> Backspace back to 3-pt Clip")
  {
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {brushNode}}});
    mdl::selectNodes(map, {brushNode});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());

    tool.addPoint(vm::vec3d{16, 16, 64}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{96, 16, 64}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{16, 96, 64}, {{0, 0, 1}});
    REQUIRE(tool.canClip());
    REQUIRE(tool.canClosePolygon());
    CHECK_FALSE(tool.hasPolygon());

    REQUIRE(tool.closePolygon());
    CHECK_FALSE(tool.canClip());
    CHECK(tool.hasPolygon());
    CHECK(tool.isPolygonClosed());
    CHECK(tool.pointCount() == 3u);
    REQUIRE(tool.polygonDecomposition().has_value());
    CHECK(tool.polygonDecomposition()->isConvex);

    // Backspace uncloses 3-pt polygon and seamlessly restores 3-pt Clip mode
    REQUIRE(tool.removeLastPoint());
    CHECK_FALSE(tool.hasPolygon());
    CHECK_FALSE(tool.isPolygonClosed());
    CHECK(tool.canClip());
    CHECK(tool.pointCount() == 3u);

    tool.deactivate();
  }

  SECTION("3-pt Clip -> 4th+ points -> concave L-shape Polygon2D -> Enter full-depth cut preserves UV scale")
  {
    auto valveFixture = MapDocumentFixture{};
    auto& valveDoc = valveFixture.create(mdl::MapFixtureConfig{mdl::MapFormat::Valve});
    auto& vMap = valveDoc.map();
    auto builder = mdl::BrushBuilder{vMap.worldNode().mapFormat(), vMap.worldBounds()};

    auto brush =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 64}}, "brick") | kdl::value();
    const vm::vec2f customScale{0.25f, 0.75f};
    for (size_t i = 0u; i < brush.faceCount(); ++i)
    {
      auto uv = brush.face(i).uvAttributes();
      uv.scale = customScale;
      REQUIRE(brush.face(i).setUvAttributes(uv).is_success());
    }
    auto* wall = new mdl::BrushNode{std::move(brush)};
    mdl::addNodes(vMap, {{vMap.editorContext().currentLayer(), {wall}}});
    mdl::selectNodes(vMap, {wall});

    auto tool = ClipTool{valveDoc};
    REQUIRE(tool.activate());

    // First 3 points form Clip mode
    tool.addPoint(vm::vec3d{16, 16, 64}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{80, 16, 64}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{80, 48, 64}, {{0, 0, 1}});
    REQUIRE(tool.canClip());
    CHECK_FALSE(tool.hasPolygon());

    // 4th point transitions seamlessly into Polygon2D; finish L-shape (6 pts)
    tool.addPoint(vm::vec3d{48, 48, 64}, {{0, 0, 1}});
    CHECK_FALSE(tool.canClip());
    CHECK(tool.hasPolygon());
    tool.addPoint(vm::vec3d{48, 80, 64}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{16, 80, 64}, {{0, 0, 1}});

    REQUIRE(tool.polygonDecomposition().has_value());
    CHECK_FALSE(tool.polygonDecomposition()->isConvex);
    CHECK(tool.polygonDecomposition()->convexParts2D.size() == 2u);

    // Enter executes full-depth compound CSG subtraction in one atomic undoable transaction
    REQUIRE(tool.performAction());
    CHECK_FALSE(tool.hasPolygon());
    REQUIRE(vMap.selection().brushes.size() > 1u);

    for (const auto* fragNode : vMap.selection().brushes)
    {
      for (const auto& face : fragNode->brush().faces())
      {
        CHECK(face.materialName() == "brick");
        CHECK(face.uvAttributes().scale.x() == Catch::Approx(customScale.x()));
        CHECK(face.uvAttributes().scale.y() == Catch::Approx(customScale.y()));
      }
    }

    REQUIRE(vMap.canUndoCommand());
    vMap.undoCommand();
    CHECK(vMap.worldNode().defaultLayer()->childCount() == 1u);
    tool.deactivate();
  }

  SECTION("Concave L-shape Polygon2D -> compound 3D volume -> cap drag, move, undo/redo, subtract")
  {
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* wall = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {wall}}});
    mdl::selectNodes(map, {wall});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());

    tool.addPoint(vm::vec3d{16, 16, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{80, 16, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{80, 48, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{48, 48, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{48, 80, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{16, 80, 128}, {{0, 0, 1}});
    REQUIRE(tool.hasPolygon());
    REQUIRE(tool.polygonDecomposition().has_value());
    CHECK(tool.polygonDecomposition()->convexParts2D.size() == 2u);

    // Extrude down by -48 u into compound 2-brush 3D volume
    REQUIRE(tool.commitPolygonExtrude(-48.0, "Extrude L-Shape"));
    REQUIRE(tool.hasVolume());
    CHECK(tool.isCompoundVolume());
    CHECK_FALSE(tool.isSingleVolumeBrush());
    CHECK(tool.volumeBrushes().size() == 2u);
    REQUIRE(tool.volumeBounds().has_value());
    CHECK(tool.volumeBounds()->min.z() == Catch::Approx(80.0));
    CHECK(tool.volumeBounds()->max.z() == Catch::Approx(128.0));

    // Cap drag: pull bottom cap down by another -16 u -> min.z becomes 64
    const auto prevBrushes = tool.volumeBrushes();
    const auto prevDecomp = tool.volumeBaseDecomposition();
    const double prevMin = tool.volumeDepthMin();
    const double prevMax = tool.volumeDepthMax();
    REQUIRE(tool.extrudeCompoundVolumeCap(false, -16.0, prevMin, prevMax));
    tool.recordVolumeStateEdit(prevBrushes, prevDecomp, prevMin, prevMax, "Extrude Bottom Cap");
    CHECK(tool.volumeBounds()->min.z() == Catch::Approx(64.0));

    // Translate entire compound volume by (+16, 0, 0)
    const auto beforeMoveBrushes = tool.volumeBrushes();
    const auto beforeMoveDecomp = tool.volumeBaseDecomposition();
    const double beforeMoveMin = tool.volumeDepthMin();
    const double beforeMoveMax = tool.volumeDepthMax();
    REQUIRE(tool.moveVolume(vm::vec3d{16, 0, 0}));
    tool.recordVolumeStateEdit(
      beforeMoveBrushes, beforeMoveDecomp, beforeMoveMin, beforeMoveMax, "Move Compound Volume");
    CHECK(tool.volumeBounds()->min.x() == Catch::Approx(32.0));

    // Tool-local undo/redo steps back through move, cap drag, and all the way to 2D polygon
    REQUIRE(tool.undo());
    CHECK(tool.volumeBounds()->min.x() == Catch::Approx(16.0));
    REQUIRE(tool.undo());
    CHECK(tool.volumeBounds()->min.z() == Catch::Approx(80.0));
    REQUIRE(tool.undo());
    CHECK_FALSE(tool.hasVolume());
    CHECK(tool.hasPolygon());

    REQUIRE(tool.redo());
    REQUIRE(tool.redo());
    REQUIRE(tool.hasVolume());
    CHECK(tool.volumeBounds()->min.z() == Catch::Approx(64.0));

    // Subtract compound volume from wall in one atomic transaction
    REQUIRE(tool.performSubtract());
    CHECK_FALSE(tool.hasVolume());
    CHECK(map.worldNode().defaultLayer()->childCount() > 1u);

    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(map.worldNode().defaultLayer()->childCount() == 1u);
    tool.deactivate();
  }

  SECTION("Self-intersecting polygon is rejected on Enter without modifying map")
  {
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* wall = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {wall}}});
    mdl::selectNodes(map, {wall});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());

    // Bowtie self-intersecting quad
    tool.addPoint(vm::vec3d{16, 16, 64}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{96, 96, 64}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{96, 16, 64}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{16, 96, 64}, {{0, 0, 1}});

    REQUIRE(tool.hasPolygon());
    CHECK_FALSE(tool.polygonDecomposition().has_value());
    CHECK_FALSE(tool.polygonError().empty());
    CHECK_FALSE(tool.canPerformPolygonSubtract());

    const size_t modCountBefore = map.modificationCount();
    CHECK_FALSE(tool.performAction());
    CHECK(tool.hasPolygon());
    CHECK(map.modificationCount() == modCountBefore);
    CHECK(map.worldNode().defaultLayer()->childCount() == 1u);

    tool.deactivate();
  }

  SECTION("Convex polygon -> single-brush 3D volume -> vertex/edge/face edit + tool undo/redo")
  {
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* wall = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {wall}}});
    mdl::selectNodes(map, {wall});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());

    tool.addPoint(vm::vec3d{32, 32, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{96, 32, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{96, 96, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{32, 96, 128}, {{0, 0, 1}});
    REQUIRE(tool.hasPolygon());
    REQUIRE(tool.polygonDecomposition().has_value());
    CHECK(tool.polygonDecomposition()->isConvex);

    REQUIRE(tool.commitPolygonExtrude(-64.0, "Extrude Quad"));
    REQUIRE(tool.hasVolume());
    CHECK(tool.isSingleVolumeBrush());
    REQUIRE(tool.volumeBrush().has_value());
    CHECK(tool.volumeBrush()->bounds() == vm::bbox3d{{32, 32, 64}, {96, 96, 128}});

    // Face edit
    mdl::Brush beforeFace = *tool.volumeBrush();
    const auto topIdx = beforeFace.findFace(vm::vec3d{0, 0, 1});
    REQUIRE(topIdx.has_value());
    REQUIRE(tool.extrudeVolumeFace(*topIdx, vm::vec3d{0, 0, 16}, beforeFace));
    tool.recordVolumeEdit(beforeFace, "Extrude Top");
    CHECK(tool.volumeBrush()->bounds().max.z() == Catch::Approx(144.0));

    // Edge edit
    mdl::Brush beforeEdge = *tool.volumeBrush();
    const vm::segment3d topEastEdge{{96, 32, 144}, {96, 96, 144}};
    REQUIRE(tool.moveVolumeEdge(topEastEdge, vm::vec3d{16, 0, 0}, beforeEdge));
    tool.recordVolumeEdit(beforeEdge, "Move Edge");
    CHECK(tool.volumeBrush()->bounds().max.x() == Catch::Approx(112.0));

    // Vertex edit
    mdl::Brush beforeVert = *tool.volumeBrush();
    REQUIRE(tool.moveVolumeVertex(vm::vec3d{32, 32, 64}, vm::vec3d{0, 0, -16}, beforeVert));
    tool.recordVolumeEdit(beforeVert, "Move Vertex");
    CHECK(tool.volumeBrush()->bounds().min.z() == Catch::Approx(48.0));

    // Tool undo & redo across all three edits
    REQUIRE(tool.undo());
    CHECK(tool.volumeBrush()->bounds().min.z() == Catch::Approx(64.0));
    REQUIRE(tool.undo());
    CHECK(tool.volumeBrush()->bounds().max.x() == Catch::Approx(96.0));
    REQUIRE(tool.redo());
    CHECK(tool.volumeBrush()->bounds().max.x() == Catch::Approx(112.0));

    REQUIRE(tool.performSubtract());
    CHECK_FALSE(tool.hasVolume());
    CHECK(map.worldNode().defaultLayer()->childCount() > 1u);
    tool.deactivate();
  }

  SECTION("FaceClipStrategy invalidates safely when target brush is modified or removed")
  {
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* targetBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    auto* refBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{128, 0, 0}, {192, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {targetBrush, refBrush}}});
    mdl::selectNodes(map, {targetBrush});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());

    REQUIRE(refBrush->brush().faceCount() == 6u);
    tool.setFace(mdl::BrushFaceHandle{refBrush, 5u});
    REQUIRE(tool.canClip());

    // Modifying the reference brush invalidates FaceClipStrategy cleanly
    auto modifiedBrush =
      builder.createCuboid(vm::bbox3d{{128, 0, 0}, {160, 64, 64}}, "stone") | kdl::value();
    REQUIRE(mdl::updateNodeContents(
      map, "Modify Ref", {{refBrush, mdl::NodeContents{std::move(modifiedBrush)}}}));
    CHECK_FALSE(tool.canClip());
    CHECK_FALSE(tool.performAction());

    // Re-arm and remove the reference brush — must invalidate without dangling dereference
    tool.setFace(mdl::BrushFaceHandle{refBrush, 0u});
    REQUIRE(tool.canClip());
    mdl::removeNodes(map, {refBrush});
    CHECK_FALSE(tool.canClip());
    CHECK_FALSE(tool.performAction());
    tool.toggleSide(); // must be a safe no-op

    tool.deactivate();
  }

  SECTION("Full-depth Enter cut on brush near worldBounds leaves zero wafer")
  {
    const auto& wb = map.worldBounds();
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), wb};
    // Valid brush right inside worldBounds (0.25u inset; old 1.0u clamp left a 0.75u wafer)
    auto* tallBrush = new mdl::BrushNode{
      builder.createCuboid(
        vm::bbox3d{{-64, -64, wb.min.z() + 0.25}, {64, 64, wb.max.z() - 0.25}}, "stone")
      | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {tallBrush}}});
    mdl::selectNodes(map, {tallBrush});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());

    tool.addPoint(vm::vec3d{-32, -32, 0}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{32, -32, 0}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{32, 32, 0}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{-32, 32, 0}, {{0, 0, 1}});
    REQUIRE(tool.hasPolygon());
    REQUIRE(tool.performAction());
    CHECK_FALSE(tool.hasPolygon());

    const auto& children = map.worldNode().defaultLayer()->children();
    REQUIRE(children.size() >= 4u);

    // No fragment may overlap the central cutout column anywhere along [wb.min.z, wb.max.z]
    const vm::bbox3d cutoutCore{
      {-16, -16, wb.min.z() + 0.25}, {16, 16, wb.max.z() - 0.25}};
    for (const auto* node : children)
    {
      const auto* b = dynamic_cast<const mdl::BrushNode*>(node);
      REQUIRE(b != nullptr);
      CHECK_FALSE(b->logicalBounds().intersects(cutoutCore));
    }

    tool.deactivate();
  }

  SECTION("PointClipStrategy vertex drag is undoable via ClipTool::undo without deleting the point")
  {
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{16.0}, "material") | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {brushNode}}});
    mdl::selectNodes(map, {brushNode});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());

    constexpr auto p0 = vm::vec3d{-16, -16, 16};
    constexpr auto p1 = vm::vec3d{16, -16, 16};
    constexpr auto movedP0 = vm::vec3d{-16, 16, 16};
    tool.addPoint(p0, {});
    tool.addPoint(p1, {});

    const auto pickAt = [&](const vm::vec3d& at) {
      const auto pickRay = vm::ray3d{at + vm::vec3d{0, 0, 100}, {0, 0, -1}};
      auto pickResult = mdl::PickResult{};
      tool.pick(pickRay, perspectiveCameraFor(pickRay), pickResult);
      return pickResult;
    };

    auto pickResult = pickAt(p0);
    REQUIRE(tool.beginDragPoint(pickResult).has_value());
    REQUIRE(tool.dragPoint(movedP0, {}));
    tool.endDragPoint();

    REQUIRE(tool.canUndo());
    REQUIRE(tool.undoName() != nullptr);
    CHECK(*tool.undoName() == "Move Clip Point");
    CHECK(pickAt(p0).empty());
    CHECK(pickAt(movedP0).all().size() == 1u);

    // Undo restores original point position without deleting the point
    REQUIRE(tool.undo());
    CHECK(tool.pointCount() == 2u);
    CHECK(pickAt(p0).all().size() == 1u);
    CHECK(pickAt(movedP0).empty());

    // Redo moves the point back
    REQUIRE(tool.redo());
    CHECK(tool.pointCount() == 2u);
    CHECK(pickAt(movedP0).all().size() == 1u);

    tool.deactivate();
  }

  SECTION(
    "setTrimDepthFromFace computes depth from parallel face, overlapping brush side face, "
    "and same-brush opposite face")
  {
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushA = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone") | kdl::value()};
    auto* brushParallel = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{160, 0, 48}, {224, 128, 96}}, "stone")
      | kdl::value()};
    auto* brushIntersecting = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{32, 32, 80}, {160, 96, 160}}, "stone")
      | kdl::value()};
    mdl::addNodes(
      map,
      {{map.editorContext().currentLayer(),
        {brushA, brushParallel, brushIntersecting}}});
    mdl::selectNodes(map, {brushA});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());

    const auto topAIdx = brushA->brush().findFace(vm::vec3d{0, 0, 1});
    const auto bottomAIdx = brushA->brush().findFace(vm::vec3d{0, 0, -1});
    const auto topParallelIdx = brushParallel->brush().findFace(vm::vec3d{0, 0, 1});
    const auto sideIntersectingIdx = brushIntersecting->brush().findFace(vm::vec3d{1, 0, 0});
    REQUIRE(topAIdx.has_value());
    REQUIRE(bottomAIdx.has_value());
    REQUIRE(topParallelIdx.has_value());
    REQUIRE(sideIntersectingIdx.has_value());

    tool.setTrimFace(mdl::BrushFaceHandle{brushA, *topAIdx});
    REQUIRE(tool.hasTrimFace());
    REQUIRE(tool.trimFullDepth());

    // Parallel face on another brush at z=96 -> depth = 128 - 96 = 32
    REQUIRE(tool.setTrimDepthFromFace(
      mdl::BrushFaceHandle{brushParallel, *topParallelIdx}, vm::vec3d{192, 64, 96}));
    CHECK_FALSE(tool.trimFullDepth());
    CHECK(tool.trimDepth() == Catch::Approx(32.0));

    // Perpendicular +X side face of intersecting brush (penetrates A down to z=80 -> depth 48)
    REQUIRE(tool.setTrimDepthFromFace(
      mdl::BrushFaceHandle{brushIntersecting, *sideIntersectingIdx},
      vm::vec3d{160, 64, 140}));
    CHECK_FALSE(tool.trimFullDepth());
    CHECK(tool.trimDepth() == Catch::Approx(48.0));

    // Parallel protruding +Z top face of intersecting brush (at z=160, ABOVE A's z=128 -> d <= 0.5)
    // must fall through to volumetric overlap depth (48 u) rather than returning false (Fable M2)
    const auto topIntersectingIdx = brushIntersecting->brush().findFace(vm::vec3d{0, 0, 1});
    REQUIRE(topIntersectingIdx.has_value());
    tool.setTrimFullDepth(true);
    REQUIRE(tool.setTrimDepthFromFace(
      mdl::BrushFaceHandle{brushIntersecting, *topIntersectingIdx},
      vm::vec3d{96, 64, 160}));
    CHECK_FALSE(tool.trimFullDepth());
    CHECK(tool.trimDepth() == Catch::Approx(48.0));

    // Opposite -Z face on same brush A -> full depth
    REQUIRE(tool.setTrimDepthFromFace(
      mdl::BrushFaceHandle{brushA, *bottomAIdx}, vm::vec3d{64, 64, 0}));
    CHECK(tool.trimFullDepth());

    // selectSingleNode clears trim face and switches selection cleanly
    REQUIRE(tool.selectSingleNode(*brushParallel));
    CHECK_FALSE(tool.hasTrimFace());
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushParallel});

    tool.deactivate();
  }

  SECTION("hasActiveSubOperation reflects points, polygon, 3D volume, FaceClip, and Auto-Trim")
  {
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushA = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {brushA}}});
    mdl::selectNodes(map, {brushA});

    auto tool = ClipTool{document};
    REQUIRE(tool.activate());
    CHECK_FALSE(tool.hasActiveSubOperation());

    // Points
    tool.addPoint(vm::vec3d{16, 16, 128}, {{0, 0, 1}});
    CHECK(tool.hasActiveSubOperation());
    CHECK(tool.reset());
    CHECK_FALSE(tool.hasActiveSubOperation());

    // Polygon2D
    tool.addPoint(vm::vec3d{16, 16, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{96, 16, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{96, 96, 128}, {{0, 0, 1}});
    tool.addPoint(vm::vec3d{16, 96, 128}, {{0, 0, 1}});
    REQUIRE(tool.hasPolygon());
    CHECK(tool.hasActiveSubOperation());

    // Volume3D
    REQUIRE(tool.commitPolygonExtrude(-32.0, "Extrude"));
    REQUIRE(tool.hasVolume());
    CHECK(tool.hasActiveSubOperation());
    CHECK(tool.reset());
    CHECK_FALSE(tool.hasActiveSubOperation());

    // FaceClip
    tool.setFace(mdl::BrushFaceHandle{brushA, 0u});
    REQUIRE(tool.canClip());
    CHECK(tool.hasActiveSubOperation());
    CHECK(tool.reset());
    CHECK_FALSE(tool.hasActiveSubOperation());

    // Auto-Trim
    tool.setTrimFace(mdl::BrushFaceHandle{brushA, 0u});
    REQUIRE(tool.hasTrimFace());
    CHECK(tool.hasActiveSubOperation());
    CHECK(tool.reset());
    CHECK_FALSE(tool.hasActiveSubOperation());

    tool.deactivate();
  }
}

} // namespace tb::ui

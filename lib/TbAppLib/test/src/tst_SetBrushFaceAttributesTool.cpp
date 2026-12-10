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
#include "gl/PerspectiveCamera.h"
#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/EditorContext.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Picking.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/WorldNode.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/PickRequest.h"
#include "ui/SetBrushFaceAttributesTool.h"
#include "ui/ToolController.h"

#include "kd/result.h"

#include "vm/approx.h"

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

mdl::PickResult pickAlongRay(mdl::Map& map, const vm::ray3d& pickRay)
{
  auto pickResult = mdl::PickResult{};
  mdl::pick(map, pickRay, pickResult);
  return pickResult;
}

mdl::PickResult pickFaceCenter(mdl::Map& map, const vm::vec3d& faceCenter)
{
  return pickAlongRay(map, vm::ray3d{faceCenter + vm::vec3d{0, 0, 500}, {0, 0, -1}});
}

gl::PerspectiveCamera perspectiveCameraFor(const vm::ray3d& pickRay)
{
  const auto viewport = gl::Camera::Viewport{0, 0, 1920, 1080};
  const auto direction = vm::vec3f{vm::normalize(pickRay.direction)};
  const auto up =
    vm::abs(direction.z()) < 0.9f ? vm::vec3f{0, 0, 1} : vm::vec3f{0, 1, 0};
  return gl::PerspectiveCamera{
    90.0f, 1.0f, 8000.0f, viewport, vm::vec3f{pickRay.origin}, direction, up};
}

mdl::PatchNode* makeFlatPatchNode(
  const double x0,
  const double x1,
  const double y0,
  const double y1,
  const double z,
  std::string materialName)
{
  using CP = mdl::BezierPatch::Point;
  const auto xm = 0.5 * (x0 + x1);
  const auto ym = 0.5 * (y0 + y1);
  auto controlPoints = std::vector<CP>{
    CP{x0, y1, z, 0.1, 0.2}, CP{xm, y1, z, 0.4, 0.2}, CP{x1, y1, z, 0.7, 0.2},
    CP{x0, ym, z, 0.1, 0.6}, CP{xm, ym, z, 0.4, 0.6}, CP{x1, ym, z, 0.7, 0.6},
    CP{x0, y0, z, 0.1, 1.0}, CP{xm, y0, z, 0.4, 1.0}, CP{x1, y0, z, 0.7, 1.0},
  };
  return new mdl::PatchNode{mdl::BezierPatch{3, 3, std::move(controlPoints), std::move(materialName)}};
}

mdl::PatchNode* makeCurvedPatchNode(
  const double x0,
  const double x1,
  const double y0,
  const double y1,
  const double z0,
  const double z1,
  std::string materialName)
{
  using CP = mdl::BezierPatch::Point;
  const auto ym = 0.5 * (y0 + y1);
  auto controlPoints = std::vector<CP>{
    CP{x0, y1, z0, 0.1, 0.2}, CP{x0, y1, z1, 0.4, 0.2}, CP{x1, y1, z1, 0.7, 0.2},
    CP{x0, ym, z0, 0.1, 0.6}, CP{x0, ym, z1, 0.4, 0.6}, CP{x1, ym, z1, 0.7, 0.6},
    CP{x0, y0, z0, 0.1, 1.0}, CP{x0, y0, z1, 0.4, 1.0}, CP{x1, y0, z1, 0.7, 1.0},
  };
  return new mdl::PatchNode{mdl::BezierPatch{3, 3, std::move(controlPoints), std::move(materialName)}};
}

} // namespace

TEST_CASE("SetBrushFaceAttributesTool")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();

  auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* brushA = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{16.0}, "material_a") | kdl::value()};
  auto* brushB = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{100, -16, -16}, {132, 16, 16}}, "material_b")
    | kdl::value()};

  mdl::addNodes(map, {{map.editorContext().currentLayer(), {brushA, brushB}}});
  mdl::selectBrushFaces(
    map, {mdl::BrushFaceHandle{brushA, *brushA->brush().findFace(vm::vec3d{0, 0, 1})}});

  const auto brushBTopFaceIndex = *brushB->brush().findFace(vm::vec3d{0, 0, 1});
  const auto brushBSideFaceIndex = *brushB->brush().findFace(vm::vec3d{1, 0, 0});

  auto tool = SetBrushFaceAttributesTool{document};
  // mouseClick, mouseDoubleClick, acceptMouseDrag and cancel are private overrides of
  // the public ToolController interface, so they must be called through the base
  // class, just like the real dispatcher (ToolBoxConnector/ToolChain) does.
  auto& controller = static_cast<ToolController&>(tool);

  SECTION("cancel always returns false")
  {
    CHECK(!controller.cancel());
  }

  SECTION("tool returns itself")
  {
    CHECK(&controller.tool() == static_cast<Tool*>(&tool));
  }

  SECTION("mouseClick requires the copy modifier, a selected face and a brush hit")
  {
    SECTION("false without the copy modifier")
    {
      auto inputState = InputState{0.0f, 0.0f};
      inputState.mouseDown(MouseButtons::Left);
      inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));
      CHECK(!controller.mouseClick(inputState));
    }

    SECTION("false without exactly one selected face")
    {
      mdl::deselectAll(map);

      auto inputState = InputState{0.0f, 0.0f};
      inputState.setModifierKeys(ModifierKeys::Alt);
      inputState.mouseDown(MouseButtons::Left);
      inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));
      CHECK(!controller.mouseClick(inputState));
    }

    SECTION("false without a brush hit")
    {
      auto inputState = InputState{0.0f, 0.0f};
      inputState.setModifierKeys(ModifierKeys::Alt);
      inputState.mouseDown(MouseButtons::Left);
      CHECK(!controller.mouseClick(inputState));
    }
  }

  SECTION("mouseClick copies attributes to only the clicked face")
  {
    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));

    CHECK(controller.mouseClick(inputState));

    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_a");
    CHECK(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_b");
  }

  SECTION(
    "mouseDoubleClick undoes the single-face transfer and applies to the whole brush")
  {
    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));

    REQUIRE(controller.mouseClick(inputState));
    REQUIRE(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_b");

    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));
    CHECK(controller.mouseDoubleClick(inputState));

    for (size_t i = 0; i < brushB->brush().faceCount(); ++i)
    {
      CHECK(brushB->brush().face(i).materialName() == "material_a");
    }
  }

  SECTION("mouseDoubleClick does nothing if the last command was not a face transfer")
  {
    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));

    CHECK(!controller.mouseDoubleClick(inputState));
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_b");
  }

  SECTION("mouseDoubleClick survives pickResult invalidation during undoCommand")
  {
    const auto pickRay = vm::ray3d{vm::vec3d{116, 0, 516}, {0, 0, -1}};
    const auto camera = perspectiveCameraFor(pickRay);

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickRequest(PickRequest{pickRay, camera});
    inputState.setPickResult(pickAlongRay(map, pickRay));

    auto connection = NotifierConnection{};
    connection += map.selectionDidChangeNotifier.connect(
      [&](const auto&) { inputState.setPickResult(mdl::PickResult::byDistance()); });

    REQUIRE(controller.mouseClick(inputState));
    REQUIRE(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_b");

    SECTION("re-picks along saved ray and applies attributes to the whole brush")
    {
      inputState.setPickResult(pickAlongRay(map, pickRay));
      CHECK(controller.mouseDoubleClick(inputState));

      for (size_t i = 0; i < brushB->brush().faceCount(); ++i)
      {
        CHECK(brushB->brush().face(i).materialName() == "material_a");
      }
    }

    SECTION("safely returns false without crashing when post-undo ray hits void")
    {
      const auto voidRay = vm::ray3d{vm::vec3d{1000, 1000, 1000}, {0, 0, 1}};
      const auto voidCamera = perspectiveCameraFor(voidRay);
      inputState.setPickRequest(PickRequest{voidRay, voidCamera});
      inputState.setPickResult(pickAlongRay(map, pickRay));

      CHECK(!controller.mouseDoubleClick(inputState));
      CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_b");
      CHECK(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_b");
    }
  }

  SECTION("acceptMouseDrag")
  {
    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);

    SECTION("returns nullptr if the drag modifiers don't apply")
    {
      auto plainInputState = InputState{0.0f, 0.0f};
      plainInputState.mouseDown(MouseButtons::Left);
      CHECK(controller.acceptMouseDrag(plainInputState) == nullptr);
    }

    SECTION("returns nullptr without exactly one selected face")
    {
      mdl::deselectAll(map);
      CHECK(controller.acceptMouseDrag(inputState) == nullptr);
    }

    SECTION("dragging across faces transfers attributes along the drag path")
    {
      auto tracker = controller.acceptMouseDrag(inputState);
      REQUIRE(tracker != nullptr);

      auto topHitState = InputState{0.0f, 0.0f};
      topHitState.setModifierKeys(ModifierKeys::Alt);
      topHitState.mouseDown(MouseButtons::Left);
      topHitState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));
      CHECK(tracker->update(topHitState));
      CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_a");
      CHECK(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_b");

      auto sideHitState = InputState{0.0f, 0.0f};
      sideHitState.setModifierKeys(ModifierKeys::Alt);
      sideHitState.mouseDown(MouseButtons::Left);
      sideHitState.setPickResult(pickAlongRay(map, vm::ray3d{{200, 0, 0}, {-1, 0, 0}}));
      CHECK(tracker->update(sideHitState));
      CHECK(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_a");

      tracker->end(sideHitState);
      CHECK(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_a");
    }

    SECTION("cancelling the drag reverts the changes")
    {
      auto tracker = controller.acceptMouseDrag(inputState);
      REQUIRE(tracker != nullptr);

      auto topHitState = InputState{0.0f, 0.0f};
      topHitState.setModifierKeys(ModifierKeys::Alt);
      topHitState.mouseDown(MouseButtons::Left);
      topHitState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));
      CHECK(tracker->update(topHitState));
      REQUIRE(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_a");

      tracker->cancel();
      CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_b");
    }
  }

  SECTION("mouseClick copies attributes from selected brush face to flat PatchNode")
  {
    auto* patch = makeFlatPatchNode(200.0, 264.0, -32.0, 32.0, 0.0, "material_c");
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {patch}}});

    const auto sourceFace = map.selection().brushFaces.front().face();

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{232.0, 0.0, 0.0}));

    CHECK(controller.mouseClick(inputState));
    CHECK(patch->patch().materialName() == "material_a");
    CHECK(map.selection().brushFaces.size() == 1u);

    for (const auto& cp : patch->patch().controlPoints())
    {
      const auto expectedUv = sourceFace.uvCoords(cp.xyz());
      CHECK(vm::vec2f{float(cp[3]), float(cp[4])} == vm::approx{expectedUv});
    }

    SECTION("mouseDoubleClick on PatchNode keeps the applied patch without undoing")
    {
      inputState.setPickResult(pickFaceCenter(map, vm::vec3d{232.0, 0.0, 0.0}));
      CHECK(controller.mouseDoubleClick(inputState));
      CHECK(patch->patch().materialName() == "material_a");
    }
  }

  SECTION("mouseClick with Alt+Ctrl copies only material to PatchNode")
  {
    auto* patch = makeFlatPatchNode(200.0, 264.0, -32.0, 32.0, 0.0, "material_c");
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {patch}}});
    const auto initialControlPoints = patch->patch().controlPoints();

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt | ModifierKeys::CtrlCmd);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{232.0, 0.0, 0.0}));

    CHECK(controller.mouseClick(inputState));
    CHECK(patch->patch().materialName() == "material_a");
    CHECK(patch->patch().controlPoints() == initialControlPoints);
  }

  SECTION("mouseClick with Alt+Shift wraps UVs onto curved PatchNode")
  {
    auto* curvedPatch =
      makeCurvedPatchNode(200.0, 264.0, -32.0, 32.0, 0.0, 32.0, "material_c");
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {curvedPatch}}});
    const auto initialControlPoints = curvedPatch->patch().controlPoints();

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt | ModifierKeys::Shift);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{232.0, 0.0, 32.0}));

    CHECK(controller.mouseClick(inputState));
    CHECK(curvedPatch->patch().materialName() == "material_a");
    CHECK(curvedPatch->patch().controlPoints() != initialControlPoints);

    // Col 0 and Col 1 share (x, y) = (200, y) at z = 0 vs z = 32; wrapped UVs must not
    // collapse them to the same UV coordinate.
    const auto& cp0 = curvedPatch->patch().controlPoint(0, 0);
    const auto& cp1 = curvedPatch->patch().controlPoint(0, 1);
    CHECK(
      vm::vec2f{float(cp0[3]), float(cp0[4])}
      != vm::approx{vm::vec2f{float(cp1[3]), float(cp1[4])}});
  }

  SECTION("acceptMouseDrag transfers attributes across brushB and a PatchNode")
  {
    auto* patch = makeFlatPatchNode(200.0, 264.0, -32.0, 32.0, 0.0, "material_c");
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {patch}}});

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);

    auto tracker = controller.acceptMouseDrag(inputState);
    REQUIRE(tracker != nullptr);

    auto brushHitState = InputState{0.0f, 0.0f};
    brushHitState.setModifierKeys(ModifierKeys::Alt);
    brushHitState.mouseDown(MouseButtons::Left);
    brushHitState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));
    CHECK(tracker->update(brushHitState));
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_a");

    auto patchHitState = InputState{0.0f, 0.0f};
    patchHitState.setModifierKeys(ModifierKeys::Alt);
    patchHitState.mouseDown(MouseButtons::Left);
    patchHitState.setPickResult(pickFaceCenter(map, vm::vec3d{232.0, 0.0, 0.0}));
    CHECK(tracker->update(patchHitState));
    CHECK(patch->patch().materialName() == "material_a");

    tracker->end(patchHitState);
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_a");
    CHECK(patch->patch().materialName() == "material_a");
    CHECK(map.selection().brushFaces.size() == 1u);
  }

  SECTION("selected PatchNode transfers attributes to another PatchNode and brushB")
  {
    auto* sourcePatch =
      makeFlatPatchNode(200.0, 264.0, -32.0, 32.0, 0.0, "material_patch");
    auto* targetPatch = makeFlatPatchNode(300.0, 364.0, -32.0, 32.0, 0.0, "material_c");
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {sourcePatch, targetPatch}}});

    mdl::deselectAll(map);
    mdl::selectNodes(map, {sourcePatch});

    auto patchInputState = InputState{0.0f, 0.0f};
    patchInputState.setModifierKeys(ModifierKeys::Alt);
    patchInputState.mouseDown(MouseButtons::Left);
    patchInputState.setPickResult(pickFaceCenter(map, vm::vec3d{332.0, 0.0, 0.0}));

    CHECK(controller.mouseClick(patchInputState));
    CHECK(targetPatch->patch().materialName() == "material_patch");
    CHECK(map.selection().patches == std::vector<mdl::PatchNode*>{sourcePatch});

    auto brushInputState = InputState{0.0f, 0.0f};
    brushInputState.setModifierKeys(ModifierKeys::Alt);
    brushInputState.mouseDown(MouseButtons::Left);
    brushInputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));

    CHECK(controller.mouseClick(brushInputState));
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_patch");
    CHECK(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_b");
    CHECK(map.selection().patches == std::vector<mdl::PatchNode*>{sourcePatch});

    brushInputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));
    CHECK(controller.mouseDoubleClick(brushInputState));
    for (size_t i = 0; i < brushB->brush().faceCount(); ++i)
    {
      CHECK(brushB->brush().face(i).materialName() == "material_patch");
    }
    CHECK(map.selection().patches == std::vector<mdl::PatchNode*>{sourcePatch});
  }
}

} // namespace tb::ui

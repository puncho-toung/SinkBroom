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
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "gl/PerspectiveCamera.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/EditorContext.h"
#include "mdl/GroupNode.h"
#include "mdl/HotspotFitter.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/HotspotSheet.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Brushes.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Picking.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/UpdateBrushFaceAttributes.h"
#include "mdl/UvAttributes.h"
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
#include "vm/bbox.h"
#include "vm/vec.h"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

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

struct ScopedTempDir
{
  std::filesystem::path path;

  explicit ScopedTempDir(const std::string& tag)
  {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path()
           / ("tb_sbfa_hs_" + tag + "_" + std::to_string(stamp));
    std::filesystem::create_directories(path);
  }

  ~ScopedTempDir()
  {
    auto ec = std::error_code{};
    std::filesystem::remove_all(path, ec);
  }
};

void drainScan(mdl::HotspotLibrary& lib)
{
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (lib.scanning() && std::chrono::steady_clock::now() < deadline)
  {
    lib.processPendingResults();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  lib.processPendingResults();
}

void installMaterials(
  mdl::Map& map, const std::vector<std::tuple<std::string, size_t, size_t>>& specs)
{
  auto mats = std::vector<gl::Material>{};
  for (const auto& [name, w, h] : specs)
  {
    mats.emplace_back(name, gl::createTextureResource(gl::Texture{w, h}));
  }
  auto collections = std::vector<gl::MaterialCollection>{};
  collections.emplace_back("sbfa_hs_test", std::move(mats));
  map.materialManager().setMaterialCollections(std::move(collections));
}

mdl::HotspotSheet makeHotspotAtlasSheet()
{
  auto sheet = mdl::HotspotSheet{};
  sheet.name = "Metal Trim Atlas";
  sheet.materials = {"textures/metal/trim_atlas"};
  sheet.looseMode = false;
  sheet.imageWidth = 2048;
  sheet.imageHeight = 2048;
  sheet.density = 8.0;
  sheet.tolerance = 2.0;
  sheet.inset = 2;
  sheet.islands = {
    mdl::HotspotIsland{
      .id = 1,
      .x = 0,
      .y = 0,
      .width = 512,
      .height = 512,
      .kind = mdl::HotspotIslandKind::Island,
      .allowTurns = true,
      .allowMirror = true,
      .weight = 1.0,
      .name = "SquarePanel"},
    mdl::HotspotIsland{
      .id = 2,
      .x = 512,
      .y = 0,
      .width = 1024,
      .height = 512,
      .kind = mdl::HotspotIslandKind::Island,
      .allowTurns = true,
      .allowMirror = true,
      .weight = 1.0,
      .name = "WidePanel"},
    mdl::HotspotIsland{
      .id = 3,
      .x = 0,
      .y = 512,
      .width = 2048,
      .height = 256,
      .kind = mdl::HotspotIslandKind::TrimU,
      .allowTurns = false,
      .allowMirror = true,
      .weight = 1.0,
      .name = "HorizontalTrim"},
  };
  sheet.nextIslandId = 4;
  return sheet;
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

    SECTION("false without a selected face or armed paint source")
    {
      mdl::deselectAll(map);
      map.setCurrentMaterialName(mdl::BrushFace::NoMaterialName);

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

    SECTION("returns nullptr without a selected face or armed paint source")
    {
      mdl::deselectAll(map);
      map.setCurrentMaterialName(mdl::BrushFace::NoMaterialName);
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

  SECTION("Alt+click paints armed material onto hit face preserving attributes and selection")
  {
    mdl::deselectAll(map);
    mdl::selectBrushFaces(map, {mdl::BrushFaceHandle{brushB, brushBTopFaceIndex}});
    REQUIRE(mdl::setBrushFaceAttributes(
      map,
      mdl::UpdateBrushFaceAttributes{
        .xOffset = mdl::SetValue{16.0f},
        .yOffset = mdl::SetValue{-8.0f},
        .rotation = mdl::SetValue{45.0f},
        .xScale = mdl::SetValue{2.0f},
        .yScale = mdl::SetValue{0.5f},
      }));
    const auto initialUv = brushB->brush().face(brushBTopFaceIndex).uvAttributes();
    REQUIRE(initialUv.offset == vm::vec2f{16.0f, -8.0f});
    REQUIRE(initialUv.scale == vm::vec2f{2.0f, 0.5f});
    REQUIRE(initialUv.rotation == 45.0f);

    // Select a whole brush (not a source face) so we verify selection stays unchanged.
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushA});
    map.setCurrentMaterialName("material_painted");
    map.setArmedPaintSource(mdl::ArmedPaintSource::Material);

    const auto modCountBefore = map.modificationCount();

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));

    CHECK(controller.mouseClick(inputState));
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_painted");
    CHECK(brushB->brush().face(brushBTopFaceIndex).uvAttributes() == initialUv);
    CHECK(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_b");
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
    CHECK(map.selection().brushFaces.empty());
    CHECK(map.modificationCount() == modCountBefore + 1u);
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Paint Material");

    map.undoCommand();
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_b");
    CHECK(brushB->brush().face(brushBTopFaceIndex).uvAttributes() == initialUv);
    CHECK(map.modificationCount() == modCountBefore);
  }

  SECTION("Alt+Ctrl paints armed material only, while Alt+Shift passes through")
  {
    mdl::deselectAll(map);
    map.setCurrentMaterialName("material_painted");
    map.setArmedPaintSource(mdl::ArmedPaintSource::Material);

    {
      const auto modCountBefore = map.modificationCount();

      auto inputState = InputState{0.0f, 0.0f};
      inputState.setModifierKeys(ModifierKeys::Alt | ModifierKeys::CtrlCmd);
      inputState.mouseDown(MouseButtons::Left);
      inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));

      CHECK(controller.mouseClick(inputState));
      CHECK(
        brushB->brush().face(brushBTopFaceIndex).materialName() == "material_painted");
      CHECK(map.modificationCount() == modCountBefore + 1u);
      REQUIRE(map.undoCommandName() != nullptr);
      CHECK(*map.undoCommandName() == "Paint Material");

      map.undoCommand();
      CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_b");
      CHECK(map.modificationCount() == modCountBefore);
    }

    // Alt+Shift is reserved for single-source attribute transfer and SelectionTool's
    // Shift+Alt+double-click connected-coplanar face selection.
    {
      const auto modCountBefore = map.modificationCount();

      auto inputState = InputState{0.0f, 0.0f};
      inputState.setModifierKeys(ModifierKeys::Alt | ModifierKeys::Shift);
      inputState.mouseDown(MouseButtons::Left);
      inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));

      CHECK(!controller.mouseClick(inputState));
      CHECK(!controller.mouseDoubleClick(inputState));
      CHECK(controller.acceptMouseDrag(inputState) == nullptr);
      CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_b");
      CHECK(map.modificationCount() == modCountBefore);
    }
  }

  SECTION("Alt+click does nothing when target already has armed material or pick is empty")
  {
    mdl::deselectAll(map);

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));

    const auto modCountBefore = map.modificationCount();
    const auto undoNameBefore =
      map.undoCommandName() ? *map.undoCommandName() : std::string{};

    map.setCurrentMaterialName("material_b");
    map.setArmedPaintSource(mdl::ArmedPaintSource::Material);
    CHECK(controller.mouseClick(inputState));
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_b");
    CHECK(map.modificationCount() == modCountBefore);
    CHECK(
      (map.undoCommandName() ? *map.undoCommandName() : std::string{}) == undoNameBefore);

    map.setCurrentMaterialName("");
    CHECK(!controller.mouseClick(inputState));
    CHECK(controller.acceptMouseDrag(inputState) == nullptr);
    CHECK(map.modificationCount() == modCountBefore);

    map.setCurrentMaterialName(mdl::BrushFace::NoMaterialName);
    CHECK(!controller.mouseClick(inputState));
    CHECK(controller.acceptMouseDrag(inputState) == nullptr);
    CHECK(map.modificationCount() == modCountBefore);
  }

  SECTION("Alt+click paints armed material onto PatchNode preserving control points")
  {
    mdl::deselectAll(map);
    auto* patch = makeFlatPatchNode(200.0, 264.0, -32.0, 32.0, 0.0, "material_c");
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {patch}}});
    const auto initialControlPoints = patch->patch().controlPoints();

    map.setCurrentMaterialName("material_painted");
    map.setArmedPaintSource(mdl::ArmedPaintSource::Material);

    const auto modCountBefore = map.modificationCount();

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{232.0, 0.0, 0.0}));

    CHECK(controller.mouseClick(inputState));
    CHECK(patch->patch().materialName() == "material_painted");
    CHECK(patch->patch().controlPoints() == initialControlPoints);
    CHECK(!map.selection().hasAny());
    CHECK(map.modificationCount() == modCountBefore + 1u);
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Paint Material");

    // Clicking again when patch already has the armed material creates no undo step.
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{232.0, 0.0, 0.0}));
    CHECK(controller.mouseClick(inputState));
    CHECK(map.modificationCount() == modCountBefore + 1u);

    map.undoCommand();
    CHECK(patch->patch().materialName() == "material_c");
    CHECK(map.modificationCount() == modCountBefore);
  }

  SECTION("Alt+drag paints multiple faces in one undo step and cancel reverts them")
  {
    mdl::deselectAll(map);
    map.setCurrentMaterialName("material_painted");
    map.setArmedPaintSource(mdl::ArmedPaintSource::Material);

    SECTION("returns nullptr when starting over empty space")
    {
      auto voidStartState = InputState{0.0f, 0.0f};
      voidStartState.setModifierKeys(ModifierKeys::Alt);
      voidStartState.mouseDown(MouseButtons::Left);
      CHECK(controller.acceptMouseDrag(voidStartState) == nullptr);
    }

    auto startState = InputState{0.0f, 0.0f};
    startState.setModifierKeys(ModifierKeys::Alt);
    startState.mouseDown(MouseButtons::Left);
    startState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));

    SECTION("commits both faces in a single undo step")
    {
      const auto modCountBefore = map.modificationCount();
      auto tracker = controller.acceptMouseDrag(startState);
      REQUIRE(tracker != nullptr);
      CHECK(
        brushB->brush().face(brushBTopFaceIndex).materialName() == "material_painted");
      CHECK(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_b");

      auto sideHitState = InputState{0.0f, 0.0f};
      sideHitState.setModifierKeys(ModifierKeys::Alt);
      sideHitState.mouseDown(MouseButtons::Left);
      sideHitState.setPickResult(
        pickAlongRay(map, vm::ray3d{{200, 0, 0}, {-1, 0, 0}}));
      CHECK(tracker->update(sideHitState));
      CHECK(
        brushB->brush().face(brushBSideFaceIndex).materialName() == "material_painted");

      tracker->end(sideHitState);
      CHECK(map.modificationCount() > modCountBefore);
      REQUIRE(map.undoCommandName() != nullptr);
      CHECK(*map.undoCommandName() == "Paint Material");

      map.undoCommand();
      CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_b");
      CHECK(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_b");
      CHECK(map.modificationCount() == modCountBefore);
    }

    SECTION("cancelling drag reverts painted faces")
    {
      auto tracker = controller.acceptMouseDrag(startState);
      REQUIRE(tracker != nullptr);
      REQUIRE(
        brushB->brush().face(brushBTopFaceIndex).materialName() == "material_painted");

      tracker->cancel();
      CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_b");
    }
  }

  SECTION("Alt+double-click paints all faces of the hit brush in one undo step")
  {
    mdl::deselectAll(map);
    map.setCurrentMaterialName("material_painted");
    map.setArmedPaintSource(mdl::ArmedPaintSource::Material);

    const auto modCountBefore = map.modificationCount();

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));

    REQUIRE(controller.mouseClick(inputState));
    REQUIRE(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_painted");
    REQUIRE(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_b");

    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));
    CHECK(controller.mouseDoubleClick(inputState));
    for (size_t i = 0u; i < brushB->brush().faceCount(); ++i)
    {
      CHECK(brushB->brush().face(i).materialName() == "material_painted");
    }
    CHECK(map.modificationCount() == modCountBefore + 1u);
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Paint Material");

    map.undoCommand();
    for (size_t i = 0u; i < brushB->brush().faceCount(); ++i)
    {
      CHECK(brushB->brush().face(i).materialName() == "material_b");
    }
    CHECK(map.modificationCount() == modCountBefore);

    // Double-clicking a face that already has the armed material still paints the rest of
    // the brush without undoing unrelated prior commands.
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));
    REQUIRE(controller.mouseClick(inputState));
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{0, 0, 16}));
    REQUIRE(controller.mouseClick(inputState));
    const auto brushATopFaceIndex = *brushA->brush().findFace(vm::vec3d{0, 0, 1});
    REQUIRE(brushA->brush().face(brushATopFaceIndex).materialName() == "material_painted");

    const auto modCountBeforeBrushB = map.modificationCount();
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));
    CHECK(controller.mouseClick(inputState));
    CHECK(map.modificationCount() == modCountBeforeBrushB);
    CHECK(controller.mouseDoubleClick(inputState));

    for (size_t i = 0u; i < brushB->brush().faceCount(); ++i)
    {
      CHECK(brushB->brush().face(i).materialName() == "material_painted");
    }
    CHECK(brushA->brush().face(brushATopFaceIndex).materialName() == "material_painted");
    CHECK(map.modificationCount() == modCountBeforeBrushB + 1u);
  }

  SECTION("selected source face supersedes armed material")
  {
    map.setCurrentMaterialName("material_other");
    map.setArmedPaintSource(mdl::ArmedPaintSource::Material);

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));

    CHECK(controller.mouseClick(inputState));
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_a");
  }

  SECTION("Alt+click paint does not absorb an immediate following edit when collation is on")
  {
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushB});
    map.setCurrentMaterialName("material_painted");
    map.setArmedPaintSource(mdl::ArmedPaintSource::Material);
    map.setIsCommandCollationEnabled(true);

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{116, 0, 16}));

    REQUIRE(controller.mouseClick(inputState));
    REQUIRE(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_painted");

    REQUIRE(mdl::setBrushFaceAttributes(
      map, mdl::UpdateBrushFaceAttributes{.xOffset = mdl::SetValue{32.0f}}));
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Change Face Attributes");

    // Undoing the UV tweak must keep the painted material intact.
    map.undoCommand();
    CHECK(brushB->brush().face(brushBTopFaceIndex).uvAttributes().offset.x() == 0.0f);
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_painted");

    map.undoCommand();
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_b");

    map.setIsCommandCollationEnabled(false);
  }
}

TEST_CASE("SetBrushFaceAttributesTool.paintHotspotSheet")
{
  auto tempDir = ScopedTempDir{"sbfa"};
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create(mdl::MapFixtureConfig{.mapFormat = mdl::MapFormat::Valve});
  auto& map = document.map();

  installMaterials(
    map,
    {
      {"textures/metal/trim_atlas", 2048u, 2048u},
      {"material_plain", 64u, 64u},
      {"material_source", 64u, 64u},
    });

  auto& lib = map.hotspotLibrary();
  lib.setUserRoot(tempDir.path);
  REQUIRE(mdl::saveHotspotSheet(
            lib,
            makeHotspotAtlasSheet(),
            mdl::SaveHotspotOptions{.name = "trim_sheet", .root = mdl::HotspotRoot::User})
            .is_success());
  lib.rescan();
  drainScan(lib);
  const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
  REQUIRE(entry != nullptr);

  auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
  auto* brushA = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-32, -32, -32}, {32, 32, 32}}, "material_source")
    | kdl::value()};
  auto* brushB = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{100, -32, -32}, {164, 32, 32}}, "material_plain")
    | kdl::value()};
  auto* patch = makeFlatPatchNode(100.0, 164.0, 100.0, 164.0, 0.0, "material_plain");

  mdl::addNodes(map, {{map.editorContext().currentLayer(), {brushA, brushB, patch}}});

  const auto brushBTopFaceIndex = *brushB->brush().findFace(vm::vec3d{0, 0, 1});
  const auto brushBSideFaceIndex = *brushB->brush().findFace(vm::vec3d{1, 0, 0});

  auto tool = SetBrushFaceAttributesTool{document};
  auto& controller = static_cast<ToolController&>(tool);

  map.setCurrentMaterialName("material_source");
  map.setSelectedHotspotSheetKey(entry->pathKey);
  REQUIRE(map.armedPaintSource() == mdl::ArmedPaintSource::HotspotSheet);

  SECTION("Alt+click fits hit brush face to armed hotspot sheet preserving selection")
  {
    mdl::selectNodes(map, {brushA});
    const auto modCountBefore = map.modificationCount();

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{132, 0, 32}));

    CHECK(controller.mouseClick(inputState));
    CHECK(
      brushB->brush().face(brushBTopFaceIndex).materialName()
      == "textures/metal/trim_atlas");
    CHECK(
      mdl::detectHotspotFit(
        brushB->brush().face(brushBTopFaceIndex), entry->sheet, &map.materialManager())
        .has_value());
    CHECK(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_plain");
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushA});
    CHECK(map.modificationCount() == modCountBefore + 1u);
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Paint Hotspot Sheet");

    map.undoCommand();
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_plain");
    CHECK(map.modificationCount() == modCountBefore);
  }

  SECTION("Alt+click fits hit PatchNode to armed hotspot sheet")
  {
    const auto modCountBefore = map.modificationCount();

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{132.0, 132.0, 0.0}));

    CHECK(controller.mouseClick(inputState));
    CHECK(patch->patch().materialName() == "textures/metal/trim_atlas");
    CHECK(
      mdl::detectHotspotFit(patch->patch(), entry->sheet, &map.materialManager())
        .has_value());
    CHECK(map.modificationCount() == modCountBefore + 1u);
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Paint Hotspot Sheet");

    map.undoCommand();
    CHECK(patch->patch().materialName() == "material_plain");
    CHECK(map.modificationCount() == modCountBefore);
  }

  SECTION("Alt+drag fits multiple faces to armed hotspot sheet in one undo step")
  {
    const auto modCountBefore = map.modificationCount();

    auto startState = InputState{0.0f, 0.0f};
    startState.setModifierKeys(ModifierKeys::Alt);
    startState.mouseDown(MouseButtons::Left);
    startState.setPickResult(pickFaceCenter(map, vm::vec3d{132, 0, 32}));

    auto tracker = controller.acceptMouseDrag(startState);
    REQUIRE(tracker != nullptr);
    CHECK(
      mdl::detectHotspotFit(
        brushB->brush().face(brushBTopFaceIndex), entry->sheet, &map.materialManager())
        .has_value());

    auto sideHitState = InputState{0.0f, 0.0f};
    sideHitState.setModifierKeys(ModifierKeys::Alt);
    sideHitState.mouseDown(MouseButtons::Left);
    sideHitState.setPickResult(
      pickAlongRay(map, vm::ray3d{{220, 0, 0}, {-1, 0, 0}}));
    CHECK(tracker->update(sideHitState));
    CHECK(
      mdl::detectHotspotFit(
        brushB->brush().face(brushBSideFaceIndex), entry->sheet, &map.materialManager())
        .has_value());

    tracker->end(sideHitState);
    CHECK(map.modificationCount() > modCountBefore);
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Paint Hotspot Sheet");

    map.undoCommand();
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_plain");
    CHECK(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_plain");
    CHECK(map.modificationCount() == modCountBefore);
  }

  SECTION("Alt+double-click fits all faces of the target brush in one undo step")
  {
    const auto modCountBefore = map.modificationCount();

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{132, 0, 32}));

    REQUIRE(controller.mouseClick(inputState));
    REQUIRE(brushB->brush().face(brushBSideFaceIndex).materialName() == "material_plain");

    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{132, 0, 32}));
    CHECK(controller.mouseDoubleClick(inputState));
    for (size_t i = 0u; i < brushB->brush().faceCount(); ++i)
    {
      CHECK(brushB->brush().face(i).materialName() == "textures/metal/trim_atlas");
      CHECK(
        mdl::detectHotspotFit(brushB->brush().face(i), entry->sheet, &map.materialManager())
          .has_value());
    }
    CHECK(map.modificationCount() == modCountBefore + 1u);
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Paint Hotspot Sheet");

    map.undoCommand();
    for (size_t i = 0u; i < brushB->brush().faceCount(); ++i)
    {
      CHECK(brushB->brush().face(i).materialName() == "material_plain");
    }
    CHECK(map.modificationCount() == modCountBefore);
  }

  SECTION("clearing active hotspot sheet returns Alt+click to armed material")
  {
    map.setSelectedHotspotSheetKey({});
    CHECK(map.armedPaintSource() == mdl::ArmedPaintSource::Material);

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{132, 0, 32}));

    CHECK(controller.mouseClick(inputState));
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_source");
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Paint Material");
  }

  SECTION("selected source face supersedes armed hotspot sheet")
  {
    mdl::selectBrushFaces(
      map,
      {mdl::BrushFaceHandle{brushA, *brushA->brush().findFace(vm::vec3d{0, 0, 1})}});
    REQUIRE(map.armedPaintSource() == mdl::ArmedPaintSource::HotspotSheet);

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{132, 0, 32}));

    CHECK(controller.mouseClick(inputState));
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_source");
  }

  SECTION("missing armed material does not paint when material catalog is loaded")
  {
    map.setSelectedHotspotSheetKey({});
    map.setCurrentMaterialName("textures/deleted/nonexistent");
    REQUIRE(map.armedPaintSource() == mdl::ArmedPaintSource::Material);

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{132, 0, 32}));

    CHECK(!controller.mouseClick(inputState));
    CHECK(controller.acceptMouseDrag(inputState) == nullptr);
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_plain");
  }

  SECTION("deleting active hotspot sheet on disk clears key and restores armed material")
  {
    auto ec = std::error_code{};
    std::filesystem::remove(entry->absolutePath, ec);
    REQUIRE(!ec);

    lib.rescan();
    drainScan(lib);

    CHECK(map.selectedHotspotSheetKey().empty());
    CHECK(map.armedPaintSource() == mdl::ArmedPaintSource::Material);

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(pickFaceCenter(map, vm::vec3d{132, 0, 32}));

    CHECK(controller.mouseClick(inputState));
    CHECK(brushB->brush().face(brushBTopFaceIndex).materialName() == "material_source");
  }

  SECTION("Alt+click hotspot paint respects HotspotSessionState allowTurns")
  {
    // Build a 2-island sheet on 2048x2048 @ 8 px/u:
    // - Island 1 (480x1024 px = 60x128 u, allowTurns = false): feasible at turn 0 on a
    //   64x128 face (rU = 64/60 = 1.067, rV = 1.0, area = 7680).
    // - Island 2 (1024x512 px = 128x64 u, allowTurns = true): infeasible at turn 0, exact
    //   1:1 fit at turn 1 (quality = 0, area = 8192 > 7680 so Island 1 cannot supercede it).
    auto turnSheet = mdl::HotspotSheet{};
    turnSheet.name = "Turn Gate Atlas";
    turnSheet.materials = {"textures/metal/trim_atlas"};
    turnSheet.looseMode = false;
    turnSheet.imageWidth = 2048;
    turnSheet.imageHeight = 2048;
    turnSheet.density = 8.0;
    turnSheet.tolerance = 1.1;
    turnSheet.inset = 2;
    turnSheet.islands = {
      mdl::HotspotIsland{
        .id = 1,
        .x = 0,
        .y = 0,
        .width = 480,
        .height = 1024,
        .kind = mdl::HotspotIslandKind::Island,
        .allowTurns = false,
        .allowMirror = false,
        .weight = 1.0,
        .name = "TallPanel"},
      mdl::HotspotIsland{
        .id = 2,
        .x = 512,
        .y = 0,
        .width = 1024,
        .height = 512,
        .kind = mdl::HotspotIslandKind::Island,
        .allowTurns = true,
        .allowMirror = false,
        .weight = 1.0,
        .name = "WidePanel"},
    };
    REQUIRE(mdl::saveHotspotSheet(
              lib,
              turnSheet,
              mdl::SaveHotspotOptions{.name = "turn_sheet", .root = mdl::HotspotRoot::User})
              .is_success());
    lib.rescan();
    drainScan(lib);
    const auto* turnEntry = lib.entryForKey("user/turn_sheet.hotspot");
    REQUIRE(turnEntry != nullptr);
    map.setSelectedHotspotSheetKey(turnEntry->pathKey);

    auto* tallBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{300, -32, 0}, {364, 32, 128}}, "material_plain")
      | kdl::value()};
    mdl::addNodes(map, {{map.editorContext().currentLayer(), {tallBrush}}});
    const auto eastFaceIndex = *tallBrush->brush().findFace(vm::vec3d{1, 0, 0});

    auto inputState = InputState{0.0f, 0.0f};
    inputState.setModifierKeys(ModifierKeys::Alt);
    inputState.mouseDown(MouseButtons::Left);
    inputState.setPickResult(
      pickAlongRay(map, vm::ray3d{{420, 0, 64}, {-1, 0, 0}}));

    map.hotspotSessionState().setAllowTurns(false);
    REQUIRE(controller.mouseClick(inputState));
    const auto fitNoTurns = mdl::detectHotspotFit(
      tallBrush->brush().face(eastFaceIndex), turnEntry->sheet, &map.materialManager());
    REQUIRE(fitNoTurns.has_value());
    CHECK(fitNoTurns->islandId == 1u);
    CHECK((fitNoTurns->turn % 2) == 0);

    map.undoCommand();
    map.hotspotSessionState().setAllowTurns(true);
    inputState.setPickResult(
      pickAlongRay(map, vm::ray3d{{420, 0, 64}, {-1, 0, 0}}));
    REQUIRE(controller.mouseClick(inputState));
    const auto fitWithTurns = mdl::detectHotspotFit(
      tallBrush->brush().face(eastFaceIndex), turnEntry->sheet, &map.materialManager());
    REQUIRE(fitWithTurns.has_value());
    CHECK(fitWithTurns->islandId == 2u);
    CHECK((fitWithTurns->turn % 2) == 1);
  }

  SECTION("Alt+drag across sibling linked groups redirects to canonical group without ping-ponging")
  {
    mdl::selectNodes(map, {brushB});
    auto* group1 = mdl::groupSelectedNodes(map, "Linked1");
    REQUIRE(group1 != nullptr);
    auto* group2 = mdl::createLinkedDuplicate(map);
    REQUIRE(group2 != nullptr);

    mdl::deselectAll(map);
    mdl::selectNodes(map, {group2});
    REQUIRE(mdl::translateSelection(map, vm::vec3d{200, 0, 0}));
    mdl::deselectAll(map);

    auto* g1Brush = dynamic_cast<mdl::BrushNode*>(group1->children().front());
    REQUIRE(g1Brush != nullptr);

    auto startState = InputState{0.0f, 0.0f};
    startState.setModifierKeys(ModifierKeys::Alt);
    startState.mouseDown(MouseButtons::Left);
    startState.setPickResult(pickFaceCenter(map, vm::vec3d{132, 0, 32}));

    auto tracker = controller.acceptMouseDrag(startState);
    REQUIRE(tracker != nullptr);
    const auto appCounterAfterFirst = map.hotspotSessionState().applicationCounter();
    const auto g1TopUvAfterFirst =
      g1Brush->brush().face(brushBTopFaceIndex).uvAttributes();

    // Dragging onto the same logical face on sibling group2 deduplicates without re-rolling
    // or replacing group1's children.
    auto g2TopState = InputState{0.0f, 0.0f};
    g2TopState.setModifierKeys(ModifierKeys::Alt);
    g2TopState.mouseDown(MouseButtons::Left);
    g2TopState.setPickResult(pickFaceCenter(map, vm::vec3d{332, 0, 32}));
    CHECK(tracker->update(g2TopState));
    CHECK(group1->children().front() == g1Brush);
    CHECK(map.hotspotSessionState().applicationCounter() == appCounterAfterFirst);
    CHECK(g1Brush->brush().face(brushBTopFaceIndex).uvAttributes() == g1TopUvAfterFirst);

    // Dragging onto a different face on sibling group2 edits group1 and updates group2.
    auto g2SideState = InputState{0.0f, 0.0f};
    g2SideState.setModifierKeys(ModifierKeys::Alt);
    g2SideState.mouseDown(MouseButtons::Left);
    g2SideState.setPickResult(
      pickAlongRay(map, vm::ray3d{{420, 0, 0}, {-1, 0, 0}}));
    CHECK(tracker->update(g2SideState));
    CHECK(group1->children().front() == g1Brush);
    CHECK(
      g1Brush->brush().face(brushBSideFaceIndex).materialName()
      == "textures/metal/trim_atlas");
    const auto appCounterAfterSide = map.hotspotSessionState().applicationCounter();

    // Returning to group1's already-painted top face stays deduplicated.
    auto g1TopAgain = InputState{0.0f, 0.0f};
    g1TopAgain.setModifierKeys(ModifierKeys::Alt);
    g1TopAgain.mouseDown(MouseButtons::Left);
    g1TopAgain.setPickResult(pickFaceCenter(map, vm::vec3d{132, 0, 32}));
    CHECK(tracker->update(g1TopAgain));
    CHECK(map.hotspotSessionState().applicationCounter() == appCounterAfterSide);

    tracker->end(g1TopAgain);
  }
}

} // namespace tb::ui

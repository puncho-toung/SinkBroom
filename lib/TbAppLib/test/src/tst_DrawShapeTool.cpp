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

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "mdl/ArchShapes.h"
#include "mdl/BrushNode.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Selection.h"
#include "prefs/Preferences.h"
#include "ui/AssembleBrushTool.h"
#include "ui/DrawShapeTool.h"
#include "ui/DrawShapeToolController3D.h"
#include "ui/DrawShapeToolExtensionManager.h"
#include "ui/DrawShapeToolParameters.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/SelectionTool.h"
#include "ui/ShapeVolumeDraft.h"
#include "ui/ToolChain.h"
#include "gl/PerspectiveCamera.h"
#include "mdl/BrushBuilder.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Picking.h"
#include "mdl/PickResult.h"
#include "mdl/WorldNode.h"

#include "kd/range_utils.h"

#include "vm/bbox.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

namespace
{

size_t indexOfExtensionNamed(
  DrawShapeToolExtensionManager& extensionManager, const std::string& name)
{
  return *kdl::index_of(extensionManager.extensions(), [&](const auto* extension) {
    return extension->name() == name;
  });
}

} // namespace

TEST_CASE("DrawShapeTool")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();

  auto tool = DrawShapeTool{document};

  constexpr auto bounds = vm::bbox3d{{0, 0, 0}, {64, 64, 64}};

  SECTION("createBrushes groups multiple brushes and names the group after the shape")
  {
    REQUIRE(pref(Preferences::GroupBrushesCreatedByShapeTool));

    const auto stairsIndex = indexOfExtensionNamed(tool.extensionManager(), "Stairs");
    REQUIRE(tool.extensionManager().setCurrentExtensionIndex(stairsIndex));

    tool.update(bounds);
    tool.createBrushes(tool.groupNameForCreatedBrushes());

    const auto& selectedNodes = map.selection().nodes;
    REQUIRE(selectedNodes.size() == 1);

    auto* groupNode = dynamic_cast<mdl::GroupNode*>(selectedNodes.front());
    REQUIRE(groupNode != nullptr);
    CHECK(groupNode->group().name() == "Stairs");
    CHECK(groupNode->childCount() > 1);
  }

  SECTION(
    "createBrushes does not group multiple brushes when "
    "GroupBrushesCreatedByShapeTool is disabled")
  {
    setPref(Preferences::GroupBrushesCreatedByShapeTool, false);

    const auto stairsIndex = indexOfExtensionNamed(tool.extensionManager(), "Stairs");
    REQUIRE(tool.extensionManager().setCurrentExtensionIndex(stairsIndex));

    tool.update(bounds);
    tool.createBrushes(tool.groupNameForCreatedBrushes());

    const auto& selectedNodes = map.selection().nodes;
    CHECK(selectedNodes.size() > 1);
    for (auto* node : selectedNodes)
    {
      CHECK(dynamic_cast<mdl::BrushNode*>(node) != nullptr);
    }

    PreferenceManager::instance().resetToDefault(
      Preferences::GroupBrushesCreatedByShapeTool);
  }

  SECTION("createBrushes does not create a group for a single brush")
  {
    // Cuboid is the default extension and always creates a single brush.
    REQUIRE(tool.extensionManager().currentExtension().name() == "Cuboid");

    tool.update(bounds);
    tool.createBrushes(tool.groupNameForCreatedBrushes());

    const auto& selectedNodes = map.selection().nodes;
    REQUIRE(selectedNodes.size() == 1);
    CHECK(dynamic_cast<mdl::BrushNode*>(selectedNodes.front()) != nullptr);
  }

  SECTION("DrawShapeToolController3D uses 2-stage 3D volume draw for Cone and Stairs")
  {
    const auto coneIndex = indexOfExtensionNamed(tool.extensionManager(), "Cone");
    REQUIRE(tool.extensionManager().setCurrentExtensionIndex(coneIndex));

    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* floorBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-256, -256, -16}, {256, 256, 0}}, "stone")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {floorBrush}}});
    mdl::deselectAll(map);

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

    auto makeInput = [&](const vm::vec3d& pt, const MouseButtonState btn) {
      const auto winPt = cam.project(vm::vec3f{pt});
      const float topDownY = static_cast<float>(cam.viewport().height) - winPt.y();
      const vm::ray3d ray{cam.pickRay(winPt.x(), topDownY)};
      InputState st{winPt.x(), topDownY};
      st.setPickRequest(PickRequest{ray, cam});
      if (btn != MouseButtons::None)
      {
        st.mouseDown(btn);
      }
      auto pr = mdl::PickResult::byDistance();
      mdl::pick(map, ray, pr);
      st.setPickResult(std::move(pr));
      return st;
    };

    DrawShapeToolController3D controller{tool, document};
    ToolController& tc = controller;

    auto s1Start = makeInput(vm::vec3d{-64, -64, 0}, MouseButtons::Left);
    auto tracker = tc.acceptMouseDrag(s1Start);
    REQUIRE(tracker != nullptr);
    auto s1End = makeInput(vm::vec3d{64, 64, 0}, MouseButtons::Left);
    CHECK(tracker->update(s1End));
    tracker->end(s1End);

    REQUIRE(tool.hasPendingShapeVolume());
    tc.mouseMove(makeInput(vm::vec3d{64, 64, 192}, MouseButtons::None));
    CHECK(tc.mouseClick(makeInput(vm::vec3d{64, 64, 192}, MouseButtons::Left)));
    CHECK_FALSE(tool.hasPendingShapeVolume());

    const auto selBounds = map.selectionBounds();
    REQUIRE(selBounds.has_value());
    CHECK(selBounds->size().z() >= 160.0);
  }

  SECTION("[H13] diverging behind-camera pick ray does not flip extrusion upside down to -worldBounds")
  {
    // Camera perched slightly above +Z looking almost horizontally in +Y, extrusion line at (0, 0, z).
    // A pick ray angled slightly upward-and-away from the extrusion axis has its closest point
    // to the extrusion line BEHIND the camera (position1 == 0).
    const vm::vec3f dir = vm::normalize(vm::vec3f{0.0f, 1.0f, 0.25f});
    const vm::vec3f right = vm::normalize(vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f}));
    const vm::vec3f up = vm::cross(right, dir);
    const gl::PerspectiveCamera cam{
      90.0f,
      1.0f,
      8000.0f,
      gl::Camera::Viewport{0, 0, 1000, 1000},
      vm::vec3f{0.0f, -64.0f, 128.0f},
      dir,
      up};

    auto draft = makeShapeVolumeDraft(
      vm::bbox3d{{-32, -32, 0}, {32, 32, 0}},
      vm::vec3d{0, 0, 0},
      vm::axis::z,
      0.0,
      1.0,
      500.0f,
      500.0f,
      map.grid(),
      map.worldBounds());

    // Ray pointing away from extrusion line (0, 0, z) in (-Y, +Z) so closest point is behind camera
    const vm::ray3d divergingRay{vm::vec3d{0.0, -64.0, 128.0}, vm::normalize(vm::vec3d{0.0, -1.0, 0.2})};
    InputState st{500.0f, 400.0f}; // mouse moved up on screen
    st.setPickRequest(PickRequest{divergingRay, cam});

    updateShapeVolumeDraftFromInput(draft, st, map.grid(), map.worldBounds(), true);
    // Must stay positive (above baseCoord = 0), never flipping to negative worldBounds
    CHECK(draft.currentBounds.min.z() >= 0.0);
    CHECK(draft.currentBounds.max.z() > 0.0);
  }

  SECTION("[M5] deactivating DrawShapeTool clears pending shape volume and preview brushes")
  {
    const auto coneIndex = indexOfExtensionNamed(tool.extensionManager(), "Cone");
    REQUIRE(tool.extensionManager().setCurrentExtensionIndex(coneIndex));
    REQUIRE(tool.active());

    auto draft = makeShapeVolumeDraft(
      vm::bbox3d{{-32, -32, 0}, {32, 32, 0}},
      vm::vec3d{0, 0, 0},
      vm::axis::z,
      0.0,
      1.0,
      500.0f,
      500.0f,
      map.grid(),
      map.worldBounds());
    tool.beginShapeVolumeExtrusion(draft);
    REQUIRE(tool.hasPendingShapeVolume());
    CHECK(tool.hasBrushes());

    REQUIRE(tool.deactivate());
    CHECK_FALSE(tool.hasPendingShapeVolume());
    CHECK_FALSE(tool.hasBrushes());
  }

  SECTION("Stage-2 left-click confirmation is gated against Stage-1 release and precedes SelectionTool")
  {
    const auto coneIndex = indexOfExtensionNamed(tool.extensionManager(), "Cone");
    REQUIRE(tool.extensionManager().setCurrentExtensionIndex(coneIndex));

    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* floorBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-256, -256, -16}, {256, 256, 0}}, "stone")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {floorBrush}}});
    mdl::deselectAll(map);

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

    auto makeInput = [&](const vm::vec3d& pt, const MouseButtonState btn) {
      const auto winPt = cam.project(vm::vec3f{pt});
      const float topDownY = static_cast<float>(cam.viewport().height) - winPt.y();
      const vm::ray3d ray{cam.pickRay(winPt.x(), topDownY)};
      InputState st{winPt.x(), topDownY};
      st.setPickRequest(PickRequest{ray, cam});
      if (btn != MouseButtons::None)
      {
        st.mouseDown(btn);
      }
      auto pr = mdl::PickResult::byDistance();
      mdl::pick(map, ray, pr);
      st.setPickResult(std::move(pr));
      return st;
    };

    ToolChain chain;
    chain.append(std::make_unique<DrawShapeToolController3D>(tool, document));
    chain.append(std::make_unique<SelectionTool>(document));

    // Stage 1: drag base footprint on floor
    auto s1Start = makeInput(vm::vec3d{-64, -64, 0}, MouseButtons::Left);
    chain.mouseDown(s1Start);
    auto tracker = chain.acceptMouseDrag(s1Start);
    REQUIRE(tracker != nullptr);
    auto s1End = makeInput(vm::vec3d{64, 64, 0}, MouseButtons::Left);
    CHECK(tracker->update(s1End));
    tracker->end(s1End);
    REQUIRE(tool.hasPendingShapeVolume());

    // Before Stage-1 release, an LMB click must be gated (NOT commit) AND consumed so
    // SelectionTool does NOT select the floor brush underneath.
    CHECK(chain.mouseClick(s1End));
    CHECK(tool.hasPendingShapeVolume());
    CHECK_FALSE(floorBrush->selected());

    // Stage-1's own mouseUp must arm stage1Released WITHOUT committing Stage 2.
    chain.mouseUp(s1End);
    CHECK(tool.hasPendingShapeVolume());

    // Move mouse to extrude height, then deliberate LMB down + click commits cleanly
    // without SelectionTool stealing the click to select the floor brush.
    auto s2Move = makeInput(vm::vec3d{64, 64, 192}, MouseButtons::None);
    chain.mouseMove(s2Move);
    auto s2Click = makeInput(vm::vec3d{64, 64, 192}, MouseButtons::Left);
    chain.mouseDown(s2Click);
    CHECK(chain.mouseClick(s2Click));
    chain.mouseUp(s2Click);

    CHECK_FALSE(tool.hasPendingShapeVolume());
    CHECK_FALSE(floorBrush->selected());
    const auto selBounds = map.selectionBounds();
    REQUIRE(selBounds.has_value());
    CHECK(selBounds->size().z() >= 160.0);
  }

  SECTION("Jittery fast Stage-2 click (<100ms CancelEvent) and double-click commit cleanly")
  {
    const auto coneIndex = indexOfExtensionNamed(tool.extensionManager(), "Cone");
    REQUIRE(tool.extensionManager().setCurrentExtensionIndex(coneIndex));

    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* floorBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-256, -256, -16}, {256, 256, 0}}, "stone")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {floorBrush}}});
    mdl::deselectAll(map);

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

    auto makeInput = [&](const vm::vec3d& pt, const MouseButtonState btn) {
      const auto winPt = cam.project(vm::vec3f{pt});
      const float topDownY = static_cast<float>(cam.viewport().height) - winPt.y();
      const vm::ray3d ray{cam.pickRay(winPt.x(), topDownY)};
      InputState st{winPt.x(), topDownY};
      st.setPickRequest(PickRequest{ray, cam});
      if (btn != MouseButtons::None)
      {
        st.mouseDown(btn);
      }
      auto pr = mdl::PickResult::byDistance();
      mdl::pick(map, ray, pr);
      st.setPickResult(std::move(pr));
      return st;
    };

    ToolChain chain;
    chain.append(std::make_unique<DrawShapeToolController3D>(tool, document));
    chain.append(std::make_unique<SelectionTool>(document));

    // Subcase 1: jittery <100ms click triggers DragStart -> CancelEvent -> Up (no Click)
    {
      auto s1Start = makeInput(vm::vec3d{-64, -64, 0}, MouseButtons::Left);
      auto tracker = chain.acceptMouseDrag(s1Start);
      REQUIRE(tracker != nullptr);
      auto s1End = makeInput(vm::vec3d{64, 64, 0}, MouseButtons::Left);
      CHECK(tracker->update(s1End));
      tracker->end(s1End);
      chain.mouseUp(s1End);
      REQUIRE(tool.hasPendingShapeVolume());

      auto s2Move = makeInput(vm::vec3d{64, 64, 192}, MouseButtons::None);
      chain.mouseMove(s2Move);

      auto s2Press = makeInput(vm::vec3d{64, 64, 192}, MouseButtons::Left);
      chain.mouseDown(s2Press);
      auto s2Drag = chain.acceptMouseDrag(s2Press);
      REQUIRE(s2Drag != nullptr);
      // Simulated <100ms accidental-drag cancel: must NOT destroy the draft!
      s2Drag->cancel();
      CHECK(tool.hasPendingShapeVolume());
      // Following mouseUp commits the shape cleanly!
      chain.mouseUp(s2Press);
      CHECK_FALSE(tool.hasPendingShapeVolume());
      CHECK(map.selectionBounds().has_value());
      mdl::removeSelectedNodes(map);
    }

    // Subcase 2: fast double-click in Stage 2 commits instead of falling through to SelectionTool
    {
      auto s1Start = makeInput(vm::vec3d{-64, -64, 0}, MouseButtons::Left);
      auto tracker = chain.acceptMouseDrag(s1Start);
      REQUIRE(tracker != nullptr);
      auto s1End = makeInput(vm::vec3d{64, 64, 0}, MouseButtons::Left);
      CHECK(tracker->update(s1End));
      tracker->end(s1End);
      chain.mouseUp(s1End);
      REQUIRE(tool.hasPendingShapeVolume());

      auto s2Move = makeInput(vm::vec3d{64, 64, 160}, MouseButtons::None);
      chain.mouseMove(s2Move);
      auto s2Dbl = makeInput(vm::vec3d{64, 64, 160}, MouseButtons::Left);
      chain.mouseDown(s2Dbl);
      CHECK(chain.mouseDoubleClick(s2Dbl));
      chain.mouseUp(s2Dbl);

      CHECK_FALSE(tool.hasPendingShapeVolume());
      CHECK_FALSE(floorBrush->selected());
      CHECK(map.selectionBounds().has_value());
    }
  }

  SECTION("Apply keeps selected nodes when shape produces zero brushes")
  {
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    SECTION("Stairs preset with treads below minimum feature size")
    {
      auto* thinBrush = new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{0, 0, 0}, {16, 64, 512}}, "stone")
        | kdl::value()};
      mdl::addNodes(map, {{&mdl::parentForNodes(map), {thinBrush}}});
      mdl::deselectAll(map);
      mdl::selectNodes(map, {thinBrush});

      const auto stairsIndex = indexOfExtensionNamed(tool.extensionManager(), "Stairs");
      REQUIRE(tool.extensionManager().setCurrentExtensionIndex(stairsIndex));
      tool.extensionManager().parameters().setStairStyle(
        DrawShapeToolParameters::StairStyle::Square);
      tool.extensionManager().parameters().setStairFloating(true);
      tool.extensionManager().parameters().setStepHeight(8.0);

      tool.extensionManager().applyParametersNotifier();
      CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{thinBrush});

      tool.applyExtensionParameters();
      CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{thinBrush});

      auto assembleTool = AssembleBrushTool{document};
      assembleTool.setShapeKind(DrawShapeToolExtensionKind::Stairs);
      assembleTool.extensionManager().parameters().setStairStyle(
        DrawShapeToolParameters::StairStyle::Square);
      assembleTool.extensionManager().parameters().setStairFloating(true);
      assembleTool.extensionManager().parameters().setStepHeight(8.0);
      CHECK_FALSE(assembleTool.applyShapeToSelection());
      CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{thinBrush});
    }

    SECTION("Styled arch on a sub-unit span")
    {
      auto* narrowBrush = new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{0, 0, 0}, {0.5, 128, 128}}, "stone")
        | kdl::value()};
      mdl::addNodes(map, {{&mdl::parentForNodes(map), {narrowBrush}}});
      mdl::deselectAll(map);
      mdl::selectNodes(map, {narrowBrush});

      const auto archIndex = indexOfExtensionNamed(tool.extensionManager(), "Arch");
      REQUIRE(tool.extensionManager().setCurrentExtensionIndex(archIndex));
      tool.extensionManager().parameters().setAxis(vm::axis::y);
      tool.extensionManager().parameters().setArchPreset(mdl::ArchPreset::GothicPointed);

      tool.extensionManager().applyParametersNotifier();
      CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{narrowBrush});
    }
  }

  SECTION("Alien stair drag direction handles same-cell flips, cancel, and Stage 2 wall extrusion")
  {
    const auto stairsIndex = indexOfExtensionNamed(tool.extensionManager(), "Stairs");
    REQUIRE(tool.extensionManager().setCurrentExtensionIndex(stairsIndex));
    tool.extensionManager().parameters().setStairStyle(
      DrawShapeToolParameters::StairStyle::Alien);

    map.grid().setSize(6); // 64-unit grid

    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* floorBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-256, -256, -16}, {256, 256, 0}}, "stone")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {floorBrush}}});
    mdl::deselectAll(map);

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

    auto makeInput = [&](const vm::vec3d& pt, const MouseButtonState btn) {
      const auto winPt = cam.project(vm::vec3f{pt});
      const float topDownY = static_cast<float>(cam.viewport().height) - winPt.y();
      const vm::ray3d ray{cam.pickRay(winPt.x(), topDownY)};
      InputState st{winPt.x(), topDownY};
      st.setPickRequest(PickRequest{ray, cam});
      if (btn != MouseButtons::None)
      {
        st.mouseDown(btn);
      }
      auto pr = mdl::PickResult::byDistance();
      mdl::pick(map, ray, pr);
      st.setPickResult(std::move(pr));
      return st;
    };

    DrawShapeToolController3D controller{tool, document};
    ToolController& tc = controller;

    // Pre-drag direction is restored on cancel even after a same-cell negative drag
    const auto preDragDir = vm::vec3d{0.0, 1.0, 1.0};
    tool.extensionManager().parameters().setStairDragDirection(preDragDir);

    const auto s1Start = makeInput(vm::vec3d{48, 48, 0}, MouseButtons::Left);
    const auto s1Drag = makeInput(vm::vec3d{16, 16, 0}, MouseButtons::Left);
    {
      auto tracker = tc.acceptMouseDrag(s1Start);
      REQUIRE(tracker != nullptr);
      CHECK(tool.extensionManager().parameters().stairDragDirection().x() == 1.0);
      CHECK(tracker->update(s1Drag));
      CHECK(tool.extensionManager().parameters().stairDragDirection().x() == 0.0);
      CHECK(tool.extensionManager().parameters().stairDragDirection().y() == 0.0);
      tracker->cancel();
      CHECK(tool.extensionManager().parameters().stairDragDirection() == preDragDir);
    }

    // Releasing after a same-cell negative drag keeps the negative direction into Stage 2
    {
      auto tracker = tc.acceptMouseDrag(s1Start);
      REQUIRE(tracker != nullptr);
      CHECK(tracker->update(s1Drag));
      tracker->end(s1Drag);
      REQUIRE(tool.hasPendingShapeVolume());
      CHECK(tool.extensionManager().parameters().stairDragDirection().x() == 0.0);
      CHECK(tool.extensionManager().parameters().stairDragDirection().y() == 0.0);
      tool.cancelPendingShapeVolume();
    }

    // Stage 2 extrusion along -X updates stairDragDirection.x() to 0.0
    tool.extensionManager().parameters().setStairDragDirection(vm::vec3d{1.0, 1.0, 1.0});
    const auto wallDraft = makeShapeVolumeDraft(
      vm::bbox3d{{128, 0, 0}, {128, 64, 64}},
      vm::vec3d{128, 64, 64},
      vm::axis::x,
      128.0,
      -1.0,
      500.0f,
      500.0f,
      map.grid(),
      map.worldBounds());
    tool.beginShapeVolumeExtrusion(wallDraft);
    CHECK(tool.extensionManager().parameters().stairDragDirection().x() == 0.0);
    CHECK(tool.extensionManager().parameters().stairDragDirection().y() == 1.0);
    tool.cancelPendingShapeVolume();

    auto assembleTool = AssembleBrushTool{document};
    assembleTool.setShapeKind(DrawShapeToolExtensionKind::Stairs);
    assembleTool.extensionManager().parameters().setStairDragDirection(
      vm::vec3d{1.0, 1.0, 1.0});
    assembleTool.beginShapeVolumeExtrusion(wallDraft);
    CHECK(assembleTool.extensionManager().parameters().stairDragDirection().x() == 0.0);
    CHECK(assembleTool.extensionManager().parameters().stairDragDirection().y() == 1.0);
    assembleTool.cancelPendingShapeVolume();
  }

  SECTION("Omitted stair steps log one warning on creation and stay silent during previews")
  {
    class CaptureLogger : public Logger
    {
    public:
      std::vector<std::pair<LogLevel, std::string>> messages;

    private:
      void doLog(const LogLevel level, const std::string_view message) override
      {
        messages.emplace_back(level, std::string{message});
      }
    };

    struct ScopedTargetLogger
    {
      MapDocument& doc;

      ScopedTargetLogger(MapDocument& d, Logger& targetLogger)
        : doc{d}
      {
        doc.setTargetLogger(&targetLogger);
      }

      ~ScopedTargetLogger() { doc.setTargetLogger(nullptr); }
    };

    auto captureLogger = CaptureLogger{};
    auto loggerGuard = ScopedTargetLogger{document, captureLogger};
    captureLogger.messages.clear();

    const auto stairsIndex = indexOfExtensionNamed(tool.extensionManager(), "Stairs");
    REQUIRE(tool.extensionManager().setCurrentExtensionIndex(stairsIndex));
    tool.extensionManager().parameters().setStairStyle(
      DrawShapeToolParameters::StairStyle::Square);
    tool.extensionManager().parameters().setStairFloating(true);
    tool.extensionManager().parameters().setStepHeight(1.0);

    // Repeated preview updates during a drag must not log
    const auto emptyFlightBounds = vm::bbox3d{{0, 0, 0}, {16, 16, 256}};
    tool.update(emptyFlightBounds);
    tool.update(emptyFlightBounds);
    tool.update(emptyFlightBounds);
    CHECK(captureLogger.messages.empty());

    // Applying when the whole flight is left out logs one warning and preserves selection
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* tallThinBrush = new mdl::BrushNode{
      builder.createCuboid(emptyFlightBounds, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {tallThinBrush}}});
    mdl::deselectAll(map);
    mdl::selectNodes(map, {tallThinBrush});

    tool.extensionManager().applyParametersNotifier();
    REQUIRE(captureLogger.messages.size() == 1u);
    CHECK(captureLogger.messages.front().first == LogLevel::Warn);
    CHECK(captureLogger.messages.front().second.find("256") != std::string::npos);
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{tallThinBrush});

    // AssembleBrushTool Apply also logs one warning when the whole flight is left out
    captureLogger.messages.clear();
    auto assembleTool = AssembleBrushTool{document};
    assembleTool.setShapeKind(DrawShapeToolExtensionKind::Stairs);
    assembleTool.extensionManager().parameters().setStairStyle(
      DrawShapeToolParameters::StairStyle::Square);
    assembleTool.extensionManager().parameters().setStairFloating(true);
    assembleTool.extensionManager().parameters().setStepHeight(1.0);
    CHECK_FALSE(assembleTool.applyShapeToSelection());
    REQUIRE(captureLogger.messages.size() == 1u);
    CHECK(captureLogger.messages.front().first == LogLevel::Warn);
    CHECK(captureLogger.messages.front().second.find("256") != std::string::npos);

    // Partial spiral flight: silent on previews, logs one warning when created
    captureLogger.messages.clear();
    tool.extensionManager().parameters().setStairStyle(
      DrawShapeToolParameters::StairStyle::Spiral);
    tool.extensionManager().parameters().setStairStepLayout(
      DrawShapeToolParameters::StairStepLayout::VerticalColumns);
    tool.extensionManager().parameters().setStairFloating(false);
    tool.extensionManager().parameters().setStepHeight(16.0);
    tool.extensionManager().parameters().setSpiralTurn(180.0);
    tool.extensionManager().parameters().setSpiralStepShape(
      DrawShapeToolParameters::SpiralStepShape::BoxWedges);
    tool.extensionManager().parameters().setSpiralInnerRadius(10.0);

    const auto partialSpiralBounds = vm::bbox3d{{0, 0, 0}, {24, 384, 2048}};
    tool.update(partialSpiralBounds);
    tool.update(partialSpiralBounds);
    CHECK(captureLogger.messages.empty());

    tool.createBrushes(tool.groupNameForCreatedBrushes());
    REQUIRE(captureLogger.messages.size() == 1u);
    CHECK(captureLogger.messages.front().first == LogLevel::Warn);
    CHECK(captureLogger.messages.front().second.find("128") != std::string::npos);

    // Cancelling a pending Stage-2 volume does not log
    captureLogger.messages.clear();
    tool.extensionManager().parameters().setStairStyle(
      DrawShapeToolParameters::StairStyle::Square);
    tool.extensionManager().parameters().setStairFloating(true);
    tool.extensionManager().parameters().setStepHeight(1.0);
    auto draft = makeShapeVolumeDraft(
      vm::bbox3d{{0, 0, 0}, {16, 16, 0}},
      vm::vec3d{16, 16, 0},
      vm::axis::z,
      0.0,
      1.0,
      500.0f,
      500.0f,
      map.grid(),
      map.worldBounds());
    draft.currentBounds = emptyFlightBounds;
    tool.beginShapeVolumeExtrusion(draft);
    tool.cancelPendingShapeVolume();
    CHECK(captureLogger.messages.empty());

    // A clean flight with no omitted steps logs nothing on creation
    tool.extensionManager().parameters().setStepHeight(16.0);
    tool.update(vm::bbox3d{{0, 0, 0}, {128, 64, 64}});
    tool.createBrushes(tool.groupNameForCreatedBrushes());
    CHECK(captureLogger.messages.empty());
  }

  SECTION("Omitted arch pieces log one warning on creation and stay silent during previews")
  {
    class CaptureLogger : public Logger
    {
    public:
      std::vector<std::pair<LogLevel, std::string>> messages;

    private:
      void doLog(const LogLevel level, const std::string_view message) override
      {
        messages.emplace_back(level, std::string{message});
      }
    };

    struct ScopedTargetLogger
    {
      MapDocument& doc;

      ScopedTargetLogger(MapDocument& d, Logger& targetLogger)
        : doc{d}
      {
        doc.setTargetLogger(&targetLogger);
      }

      ~ScopedTargetLogger() { doc.setTargetLogger(nullptr); }
    };

    auto captureLogger = CaptureLogger{};
    auto loggerGuard = ScopedTargetLogger{document, captureLogger};
    captureLogger.messages.clear();

    const auto archIndex = indexOfExtensionNamed(tool.extensionManager(), "Arch");
    REQUIRE(tool.extensionManager().setCurrentExtensionIndex(archIndex));
    tool.extensionManager().parameters().setAxis(vm::axis::y);
    tool.extensionManager().parameters().setCircleShape(mdl::EdgeAlignedCircle{24});
    tool.extensionManager().parameters().setThickness(1.0);
    tool.extensionManager().parameters().setCreateSpandrel(false);
    auto profile = mdl::makeArchPresetProfile(mdl::ArchPreset::GothicPointed);
    profile.sharpness = 1.0;
    tool.extensionManager().parameters().setArchProfile(profile);

    // Repeated preview updates on an arch that drops foot slivers must not log
    const auto droppingArchBounds = vm::bbox3d{{0, 0, 0}, {64, 64, 2}};
    tool.update(droppingArchBounds);
    tool.update(droppingArchBounds);
    tool.update(droppingArchBounds);
    CHECK(captureLogger.messages.empty());

    // Creating the brushes logs one warning naming the dropped pieces
    tool.createBrushes(tool.groupNameForCreatedBrushes());
    REQUIRE(captureLogger.messages.size() == 1u);
    CHECK(captureLogger.messages.front().first == LogLevel::Warn);
    CHECK(captureLogger.messages.front().second.starts_with("Arch:"));

    // Applying a styled arch to a sub-unit span logs one warning and preserves selection
    captureLogger.messages.clear();
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* narrowBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {0.5, 128, 128}}, "stone")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {narrowBrush}}});
    mdl::deselectAll(map);
    mdl::selectNodes(map, {narrowBrush});

    tool.extensionManager().applyParametersNotifier();
    REQUIRE(captureLogger.messages.size() == 1u);
    CHECK(captureLogger.messages.front().first == LogLevel::Warn);
    CHECK(captureLogger.messages.front().second.starts_with("Arch:"));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{narrowBrush});

    // AssembleBrushTool Apply also logs one warning when no arch brushes are built
    captureLogger.messages.clear();
    auto assembleTool = AssembleBrushTool{document};
    assembleTool.setShapeKind(DrawShapeToolExtensionKind::Arch);
    assembleTool.extensionManager().parameters().setAxis(vm::axis::y);
    assembleTool.extensionManager().parameters().setArchProfile(profile);
    CHECK_FALSE(assembleTool.applyShapeToSelection());
    REQUIRE(captureLogger.messages.size() == 1u);
    CHECK(captureLogger.messages.front().first == LogLevel::Warn);
    CHECK(captureLogger.messages.front().second.starts_with("Arch:"));
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{narrowBrush});

    // Cancelling a pending Stage-2 volume for a dropping arch does not log
    captureLogger.messages.clear();
    auto draft = makeShapeVolumeDraft(
      vm::bbox3d{{0, 0, 0}, {64, 64, 0}},
      vm::vec3d{64, 64, 0},
      vm::axis::z,
      0.0,
      1.0,
      500.0f,
      500.0f,
      map.grid(),
      map.worldBounds());
    draft.currentBounds = droppingArchBounds;
    tool.beginShapeVolumeExtrusion(draft);
    tool.cancelPendingShapeVolume();
    CHECK(captureLogger.messages.empty());

    // A clean styled arch with no dropped pieces logs nothing on creation
    tool.extensionManager().parameters().setArchPreset(
      mdl::ArchPreset::OrientalFlaredLintel);
    tool.update(vm::bbox3d{{0, 0, 0}, {128, 64, 128}});
    tool.createBrushes(tool.groupNameForCreatedBrushes());
    CHECK(captureLogger.messages.empty());
  }
}

} // namespace tb::ui

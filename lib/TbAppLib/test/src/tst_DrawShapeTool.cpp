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

#include "base/PreferenceManager.h"
#include "mdl/BrushNode.h"
#include "mdl/GroupNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Selection.h"
#include "prefs/Preferences.h"
#include "ui/DrawShapeTool.h"
#include "ui/DrawShapeToolController3D.h"
#include "ui/DrawShapeToolExtensionManager.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "gl/PerspectiveCamera.h"
#include "mdl/BrushBuilder.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Picking.h"
#include "mdl/PickResult.h"
#include "mdl/WorldNode.h"

#include "kd/range_utils.h"

#include "vm/bbox.h"

#include <algorithm>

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
}

} // namespace tb::ui

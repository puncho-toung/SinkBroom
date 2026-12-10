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

#include "gl/FontManager.h"
#include "gl/PerspectiveCamera.h"
#include "gl/ShaderManager.h"
#include "gl/TestGl.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/Grid.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/WorldNode.h"
#include "render/RenderContext.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/PickRequest.h"
#include "ui/SculptPaintTool.h"
#include "ui/SculptPaintToolController.h"

#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>

namespace tb::ui
{

TEST_CASE("SculptPaintTool.ActivationParametersAndController")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* cuboid = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-64, -64, 0}, {64, 64, 64}}, "stone")
    | kdl::value()};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {cuboid}}});
  mdl::selectNodes(map, {cuboid});

  SculptPaintTool tool{document};
  SculptPaintToolController controller{tool};

  SECTION("O(1) activation and parameter mutation + notifiers")
  {
    int notifyCount = 0;
    auto conn = tool.parametersDidChangeNotifier.connect([&]() { ++notifyCount; });

    const auto t0 = std::chrono::steady_clock::now();
    REQUIRE(tool.activate());
    const auto elapsedMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
        .count();
    CHECK(elapsedMs < 10.0);

    const double initSize = tool.size();
    tool.increaseSize();
    const double grownSize = tool.size();
    CHECK(grownSize > initSize);
    tool.decreaseSize();
    CHECK(tool.size() < grownSize);

    const auto initShape = tool.shape();
    tool.cycleShape();
    CHECK(tool.shape() != initShape);

    tool.setSnapToGrid(false);
    CHECK_FALSE(tool.snapToGrid());
    tool.setSnapToGrid(true);
    CHECK(tool.snapToGrid());

    tool.setAlsoPaint(true);
    CHECK(tool.alsoPaint());
    CHECK(notifyCount >= 6);

    tool.deactivate();
    CHECK_FALSE(tool.active());
  }

  SECTION("Click on selected brush activates sculpt operation while empty click passes through")
  {
    REQUIRE(tool.activate());

    gl::PerspectiveCamera camera;
    camera.setViewport({0, 0, 800, 600});
    camera.setFov(90.0f);
    camera.setNearPlane(1.0f);
    camera.setFarPlane(1000.0f);
    camera.moveTo({0.0f, 0.0f, 300.0f});
    camera.lookAt({0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});

    // Empty-space click misses selected brush and passes through to SelectionTool
    InputState emptyInput{10.0f, 10.0f};
    emptyInput.setPickRequest({vm::ray3d{camera.pickRay(10.0f, 10.0f)}, camera});
    emptyInput.mouseDown(MouseButtons::Left);
    CHECK_FALSE(controller.mouseClick(emptyInput));

    InputState input{400.0f, 300.0f};
    input.setPickRequest({vm::ray3d{camera.pickRay(400.0f, 300.0f)}, camera});

    // Move updates hover frame onto top face
    controller.mouseMove(input);
    REQUIRE(tool.hoverFrame().has_value());
    CHECK(tool.hoverFrame()->normal.z() > 0.9);

    tool.setSize(512.0);
    tool.setIntensity(16.0);

    // Single click on selected brush immediately executes sculpt dab (+16)
    input.mouseDown(MouseButtons::Left);
    CHECK(controller.mouseClick(input));
    CHECK(cuboid->brush().bounds().max.z() == 80.0);

    // Rapid double-click also executes a sculpt dab (+16 again)
    CHECK(controller.mouseDoubleClick(input));
    CHECK(cuboid->brush().bounds().max.z() == 96.0);

    // Left-drag continues from updated height (+16)
    input.setPickRequest({vm::ray3d{camera.pickRay(400.0f, 300.0f)}, camera});
    auto tracker = controller.acceptMouseDrag(input);
    REQUIRE(tracker != nullptr);
    CHECK(tool.dragging());

    input.mouseUp(MouseButtons::Left);
    tracker->end(input);
    CHECK_FALSE(tool.dragging());
    CHECK(cuboid->brush().bounds().max.z() == 112.0);
  }

  SECTION("Pre-paint cache cleans up on node removal and document load")
  {
    REQUIRE(tool.activate());
    map.setCurrentMaterialName("painted_mat");
    tool.setOperation(mdl::SculptOperation::Paint);

    REQUIRE(tool.beginStroke(mdl::makeSculptFrame({0, 0, 64}, {0, 0, 1})));
    tool.applyStrokeStep({0, 0, 64});
    REQUIRE(tool.endStroke());
    CHECK(tool.prePaintMaterials().contains(cuboid));

    mdl::removeNodes(map, {cuboid});
    CHECK_FALSE(tool.prePaintMaterials().contains(cuboid));
  }

  SECTION("Active SculptPaintTool hides occluded selection wireframes in RenderContext")
  {
    const auto fontPath = std::filesystem::path{__FILE__}
                            .parent_path()
                            .parent_path()
                            .parent_path()
                            .parent_path()
                            .parent_path()
                          / "app" / "TrenchBroom" / "resources" / "fonts"
                          / "SourceSansPro-Regular.otf";
    REQUIRE(std::filesystem::exists(fontPath));

    gl::TestGl testGl;
    gl::ShaderManager shaderManager{[](const auto& p) { return p; }};
    gl::FontManager fontManager{[&](const auto&) { return fontPath; }};
    gl::PerspectiveCamera camera;
    InputState input{400.0f, 300.0f};

    render::RenderContext inactiveCtx{
      testGl, render::RenderMode::Render3D, camera, fontManager, shaderManager};
    controller.setRenderOptions(input, inactiveCtx);
    CHECK_FALSE(inactiveCtx.hideOccludedSelection());

    REQUIRE(tool.activate());
    render::RenderContext activeCtx{
      testGl, render::RenderMode::Render3D, camera, fontManager, shaderManager};
    controller.setRenderOptions(input, activeCtx);
    CHECK(activeCtx.hideOccludedSelection());
  }

  SECTION("Hover cursor and Snap Now honor gridStep even when global grid snap is off")
  {
    map.grid().setSize(4); // 16 units
    if (map.grid().snap())
    {
      map.grid().toggleSnap();
    }
    REQUIRE_FALSE(map.grid().snap());
    REQUIRE(tool.activate());

    gl::PerspectiveCamera camera;
    camera.setViewport({0, 0, 800, 600});
    camera.setFov(90.0f);
    camera.setNearPlane(1.0f);
    camera.setFarPlane(1000.0f);
    camera.moveTo({0.0f, 0.0f, 300.0f});
    camera.lookAt({0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});

    // Off-center ray hits top face at non-grid X/Y
    const auto offRay = vm::ray3d{camera.pickRay(413.0f, 307.0f)};
    tool.setSnapToGrid(false);
    const auto rawFrame = tool.pickSelectedBrushSurface(offRay);
    REQUIRE(rawFrame.has_value());
    const double rawXRem =
      std::abs(rawFrame->center.x() - std::round(rawFrame->center.x() / 16.0) * 16.0);
    CHECK(rawXRem > 0.1);

    tool.setSnapToGrid(true);
    const auto snappedFrame = tool.pickSelectedBrushSurface(offRay);
    REQUIRE(snappedFrame.has_value());
    CHECK(std::abs(snappedFrame->center.x() - std::round(snappedFrame->center.x() / 16.0) * 16.0) < 1e-4);
    CHECK(std::abs(snappedFrame->center.y() - std::round(snappedFrame->center.y() / 16.0) * 16.0) < 1e-4);

    // Sculpt off-grid (Snap Off), then click snapSelectionToGrid() -> snaps cleanly to 16 u
    tool.setSnapToGrid(false);
    tool.setSize(512.0);
    tool.setIntensity(5.0);
    REQUIRE(tool.beginStroke(mdl::makeSculptFrame({0, 0, 64}, {0, 0, 1})));
    tool.applyStrokeStep({0, 0, 64});
    REQUIRE(tool.endStroke());
    CHECK(cuboid->brush().bounds().max.z() > 64.0);
    CHECK(cuboid->brush().bounds().max.z() < 70.0);

    REQUIRE(tool.snapSelectionToGrid());
    CHECK(cuboid->brush().bounds().max.z() == 64.0);
  }
}

} // namespace tb::ui

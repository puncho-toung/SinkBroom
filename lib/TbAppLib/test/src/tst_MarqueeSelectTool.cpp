/*
 Copyright (C) 2026 TrenchBroom contributors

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
#include "gl/FontManager.h"
#include "gl/OrthographicCamera.h"
#include "gl/PerspectiveCamera.h"
#include "gl/ShaderManager.h"
#include "gl/TestGl.h"
#include "gl/VboManager.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/GroupNode.h"
#include "mdl/Hit.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_NodeVisibility.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/NodeTree.h"
#include "mdl/PickResult.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/MapRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/StateBrushRenderer.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/MarqueeSelectTool.h"
#include "ui/MarqueeSelectToolController.h"

#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>

#include <filesystem>
#include <unordered_set>
#include <vector>

namespace tb::ui
{
using Catch::Matchers::UnorderedEquals;

namespace
{

vm::vec2f toWindowPos(const gl::Camera& camera, const vm::vec3d& worldPoint)
{
  const auto p = camera.project(vm::vec3f{worldPoint});
  const auto& vp = camera.viewport();
  return vm::vec2f{p.x(), static_cast<float>(vp.height) - p.y()};
}

void initTestPerspectiveCamera(gl::PerspectiveCamera& cam)
{
  cam.setViewport({0, 0, 800, 600});
  cam.setFov(90.0f);
  cam.setNearPlane(1.0f);
  cam.setFarPlane(8000.0f);
  cam.moveTo({0.0f, -256.0f, 0.0f});
  cam.lookAt({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
}

void initTestOrthoCamera(gl::OrthographicCamera& cam)
{
  cam.setViewport({0, 0, 800, 600});
  cam.setNearPlane(1.0f);
  cam.setFarPlane(8000.0f);
  cam.moveTo({0.0f, 0.0f, 512.0f});
  cam.setDirection({0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
}

InputState makeDragInput(
  const gl::Camera& camera,
  const vm::vec2f& pos,
  const ModifierKeyState modifiers = ModifierKeys::None)
{
  auto input = InputState{pos.x(), pos.y()};
  input.setPickRequest({vm::ray3d{camera.pickRay(pos.x(), pos.y())}, camera});
  input.mouseDown(MouseButtons::Left);
  input.setModifierKeys(modifiers);
  return input;
}

} // namespace

TEST_CASE("MarqueeSelectTool")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();

  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
  };

  auto* leftBrush = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-112, -16, -16}, {-80, 16, 16}}, "mat")
    | kdl::value()};
  auto* centerBrush = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-16, -16, -16}, {16, 16, 16}}, "mat")
    | kdl::value()};
  auto* rightBrush = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{80, -16, -16}, {112, 16, 16}}, "mat")
    | kdl::value()};
  auto* occludedBackBrush = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-16, 64, -16}, {16, 96, 16}}, "mat")
    | kdl::value()};
  auto* behindCameraBrush = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-16, -400, -16}, {16, -350, 16}}, "mat")
    | kdl::value()};

  mdl::addNodes(
    map,
    {{&mdl::parentForNodes(map),
      {leftBrush, centerBrush, rightBrush, occludedBackBrush, behindCameraBrush}}});

  auto tool = MarqueeSelectTool{document};
  auto controller = MarqueeSelectToolController{tool, document};

  SECTION("Touch vs Enclose in Perspective and Orthographic cameras")
  {
    auto persp = gl::PerspectiveCamera{};
    initTestPerspectiveCamera(persp);
    auto ortho = gl::OrthographicCamera{};
    initTestOrthoCamera(ortho);

    // Box spans X in [-96, 20]: fully encloses centerBrush & occludedBackBrush,
    // touches leftBrush edge, excludes rightBrush & behindCameraBrush
    const auto p0Persp = toWindowPos(persp, {-96.0, 0.0, -32.0});
    const auto p1Persp = toWindowPos(persp, {24.0, 0.0, 32.0});

    tool.setEnclose(false);
    const auto touchedPersp = tool.evaluateNodes(persp, p0Persp, p1Persp);
    CHECK_THAT(
      touchedPersp,
      UnorderedEquals(
        std::vector<mdl::Node*>{leftBrush, centerBrush, occludedBackBrush}));

    tool.setEnclose(true);
    const auto enclosedPersp = tool.evaluateNodes(persp, p0Persp, p1Persp);
    CHECK_THAT(
      enclosedPersp,
      UnorderedEquals(std::vector<mdl::Node*>{centerBrush, occludedBackBrush}));

    const auto p0Ortho = toWindowPos(ortho, {-96.0, -32.0, 0.0});
    const auto p1Ortho = toWindowPos(ortho, {24.0, 112.0, 0.0});

    tool.setEnclose(false);
    const auto touchedOrtho = tool.evaluateNodes(ortho, p0Ortho, p1Ortho);
    CHECK_THAT(
      touchedOrtho,
      UnorderedEquals(
        std::vector<mdl::Node*>{leftBrush, centerBrush, occludedBackBrush}));

    tool.setEnclose(true);
    const auto enclosedOrtho = tool.evaluateNodes(ortho, p0Ortho, p1Ortho);
    CHECK_THAT(
      enclosedOrtho,
      UnorderedEquals(std::vector<mdl::Node*>{centerBrush, occludedBackBrush}));

    PreferenceManager::instance().resetToDefault(Preferences::MarqueeSelectEnclose);
  }

  SECTION("Near-plane straddling rejection in Enclose and acceptance in Touch")
  {
    auto persp = gl::PerspectiveCamera{};
    initTestPerspectiveCamera(persp);
    // Straddles camera Y = -256 (camera looks along +Y)
    auto* straddleBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-8, -280, -8}, {8, -200, 8}}, "mat")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {straddleBrush}}});

    const auto frustum =
      ScreenMarqueeFrustum{persp, vm::vec2f{0.0f, 0.0f}, vm::vec2f{800.0f, 600.0f}};
    CHECK(frustum.matchesBounds(straddleBrush->physicalBounds(), MarqueeMode::Touch));
    CHECK_FALSE(
      frustum.matchesBounds(straddleBrush->physicalBounds(), MarqueeMode::Enclose));
    CHECK_FALSE(
      frustum.matchesBounds(behindCameraBrush->physicalBounds(), MarqueeMode::Touch));
  }

  SECTION("Closed vs open group handling, hidden nodes, and brush entities")
  {
    auto ortho = gl::OrthographicCamera{};
    initTestOrthoCamera(ortho);
    mdl::selectNodes(map, {leftBrush, centerBrush});
    auto* group = mdl::groupSelectedNodes(map, "test_group");
    REQUIRE(group != nullptr);
    mdl::deselectAll(map);

    // Brush entity (EntityNode with child BrushNode)
    auto* brushEntity = new mdl::EntityNode{mdl::Entity{{{"classname", "func_wall"}}}};
    auto* entityBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{24, -16, -16}, {48, 16, 16}}, "mat")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushEntity}}});
    mdl::addNodes(map, {{brushEntity, {entityBrush}}});

    // Hidden brush must be excluded
    mdl::hideNodes(map, {rightBrush});

    const auto p0 = toWindowPos(ortho, {-96.0, -32.0, 0.0});
    const auto p1 = toWindowPos(ortho, {128.0, 32.0, 0.0});

    // Touch picks closed group as a whole and entityBrush (not empty-less EntityNode parent)
    tool.setEnclose(false);
    CHECK_THAT(
      tool.evaluateNodes(ortho, p0, p1),
      UnorderedEquals(std::vector<mdl::Node*>{group, entityBrush}));

    // Enclose misses group (leftBrush extends to -112) and takes only entityBrush
    tool.setEnclose(true);
    CHECK_THAT(
      tool.evaluateNodes(ortho, p0, p1),
      UnorderedEquals(std::vector<mdl::Node*>{entityBrush}));

    // Opening the group exposes centerBrush while excluding leftBrush
    mdl::openGroup(map, *group);
    CHECK_THAT(
      tool.evaluateNodes(ortho, p0, p1),
      UnorderedEquals(std::vector<mdl::Node*>{centerBrush}));
    mdl::closeGroup(map);

    PreferenceManager::instance().resetToDefault(Preferences::MarqueeSelectEnclose);
  }

  SECTION("Controller drag Replace, Add, Subtract, Cancel, Inactive, and Paint rejection")
  {
    auto ortho = gl::OrthographicCamera{};
    initTestOrthoCamera(ortho);
    tool.setEnclose(false);

    const auto p0 = toWindowPos(ortho, {-120.0, -32.0, 0.0});
    const auto p1 = toWindowPos(ortho, {24.0, 32.0, 0.0});
    const auto pRight0 = toWindowPos(ortho, {72.0, -32.0, 0.0});
    const auto pRight1 = toWindowPos(ortho, {120.0, 32.0, 0.0});

    // Shift+Ctrl falls through to SelectionTool paint-select
    CHECK(
      controller.acceptMouseDrag(
        makeDragInput(ortho, p0, ModifierKeys::Shift | ModifierKeys::CtrlCmd))
      == nullptr);

    // Drag starting directly on an unselected brush succeeds (A2)
    const auto overCenter = toWindowPos(ortho, {0.0, 0.0, 0.0});
    auto replaceTracker = controller.acceptMouseDrag(makeDragInput(ortho, overCenter));
    REQUIRE(replaceTracker != nullptr);
    CHECK(replaceTracker->update(makeDragInput(ortho, p1)));
    replaceTracker->end(makeDragInput(ortho, p1));
    CHECK_THAT(
      map.selection().nodes,
      UnorderedEquals(std::vector<mdl::Node*>{centerBrush}));

    // Undo restores prior empty selection in a single step
    CHECK(map.canUndoCommand());
    map.undoCommand();
    CHECK(map.selection().nodes.empty());

    // Plain marquee replaces selection
    auto tracker1 = controller.acceptMouseDrag(makeDragInput(ortho, p0));
    REQUIRE(tracker1 != nullptr);
    tracker1->update(makeDragInput(ortho, p1));
    tracker1->end(makeDragInput(ortho, p1));
    CHECK_THAT(
      map.selection().nodes,
      UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush}));

    // Shift+drag adds rightBrush without dropping existing selection
    auto addTracker =
      controller.acceptMouseDrag(makeDragInput(ortho, pRight0, ModifierKeys::Shift));
    REQUIRE(addTracker != nullptr);
    addTracker->update(makeDragInput(ortho, pRight1, ModifierKeys::Shift));
    addTracker->end(makeDragInput(ortho, pRight1, ModifierKeys::Shift));
    CHECK_THAT(
      map.selection().nodes,
      UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush, rightBrush}));

    // Ctrl+drag subtracts rightBrush cleanly
    auto subTracker =
      controller.acceptMouseDrag(makeDragInput(ortho, pRight0, ModifierKeys::CtrlCmd));
    REQUIRE(subTracker != nullptr);
    subTracker->update(makeDragInput(ortho, pRight1, ModifierKeys::CtrlCmd));
    subTracker->end(makeDragInput(ortho, pRight1, ModifierKeys::CtrlCmd));
    CHECK_THAT(
      map.selection().nodes,
      UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush}));

    // Cancel leaves selection and undo stack untouched
    const auto* undoNameBeforeCancel = map.undoCommandName();
    auto cancelTracker = controller.acceptMouseDrag(makeDragInput(ortho, pRight0));
    REQUIRE(cancelTracker != nullptr);
    cancelTracker->update(makeDragInput(ortho, pRight1));
    cancelTracker->cancel();
    CHECK_THAT(
      map.selection().nodes,
      UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush}));
    CHECK(map.undoCommandName() == undoNameBeforeCancel);

    // Deactivated tool rejects all drags
    REQUIRE(tool.deactivate());
    CHECK(controller.acceptMouseDrag(makeDragInput(ortho, p0)) == nullptr);
  }

  SECTION("Over-threshold marquee commits exact set")
  {
    setPref(Preferences::PictureDragThreshold, 2);
    auto ortho = gl::OrthographicCamera{};
    initTestOrthoCamera(ortho);
    tool.setEnclose(false);

    const auto p0 = toWindowPos(ortho, {-120.0, -32.0, 0.0});
    const auto p1 = toWindowPos(ortho, {120.0, 32.0, 0.0});
    auto tracker = controller.acceptMouseDrag(makeDragInput(ortho, p0));
    REQUIRE(tracker != nullptr);
    tracker->update(makeDragInput(ortho, p1));
    tracker->end(makeDragInput(ortho, p1));

    CHECK_THAT(
      map.selection().nodes,
      UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush, rightBrush}));

    PreferenceManager::instance().resetToDefault(Preferences::PictureDragThreshold);
  }

  SECTION("DynamicAabbTree step_classified 50k parity")
  {
    auto items = std::vector<std::pair<vm::bbox3d, size_t>>{};
    items.reserve(50000u);
    for (size_t i = 0u; i < 50000u; ++i)
    {
      const double x = static_cast<double>((i % 250u) * 64u) - 8000.0;
      const double y = static_cast<double>((i / 250u) * 64u) - 6400.0;
      const auto box = vm::bbox3d{{x, y, -16.0}, {x + 32.0, y + 32.0, 16.0}};
      items.emplace_back(box, i);
    }

    auto tree = mdl::DynamicAabbTree<double, size_t>{};
    tree.build(std::move(items));

    auto ortho = gl::OrthographicCamera{};
    initTestOrthoCamera(ortho);
    ortho.setViewport({0, 0, 1200, 900});
    ortho.moveTo({0.0f, 0.0f, 4096.0f});
    ortho.setZoom(0.1f);

    const auto p0 = toWindowPos(ortho, {-2000.0, -1500.0, 0.0});
    const auto p1 = toWindowPos(ortho, {2200.0, 1800.0, 0.0});
    const auto frustum = ScreenMarqueeFrustum{ortho, p0, p1};

    for (const auto mode : {MarqueeMode::Touch, MarqueeMode::Enclose})
    {
      auto chunkedMatches = std::unordered_set<size_t>{};
      auto cursor = tree.begin_classified();
      size_t steps = 0u;
      while (!cursor.finished)
      {
        tree.step_classified(
          cursor,
          [&](const vm::bbox3d& b) { return frustum.classifyBounds(b); },
          [&](const size_t idx, const bool fullyInside) {
            const double x = static_cast<double>((idx % 250u) * 64u) - 8000.0;
            const double y = static_cast<double>((idx / 250u) * 64u) - 6400.0;
            const auto box = vm::bbox3d{{x, y, -16.0}, {x + 32.0, y + 32.0, 16.0}};
            if (fullyInside || frustum.matchesBounds(box, mode))
            {
              chunkedMatches.insert(idx);
            }
          },
          256u);
        ++steps;
      }
      REQUIRE(steps > 1u);

      auto bruteMatches = std::unordered_set<size_t>{};
      for (size_t idx = 0u; idx < 50000u; ++idx)
      {
        const double x = static_cast<double>((idx % 250u) * 64u) - 8000.0;
        const double y = static_cast<double>((idx / 250u) * 64u) - 6400.0;
        const auto box = vm::bbox3d{{x, y, -16.0}, {x + 32.0, y + 32.0, 16.0}};
        if (frustum.matchesBounds(box, mode))
        {
          bruteMatches.insert(idx);
        }
      }

      CHECK(chunkedMatches == bruteMatches);
    }
  }

  SECTION("B9 live GPU brush highlights update during render and clear on cancel/end/threshold")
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
    gl::VboManager vboManager;

    auto ortho = gl::OrthographicCamera{};
    initTestOrthoCamera(ortho);
    tool.setEnclose(false);

    const auto p0 = toWindowPos(ortho, {-120.0, -32.0, 0.0});
    const auto p1 = toWindowPos(ortho, {24.0, 32.0, 0.0});
    const auto pAll = toWindowPos(ortho, {120.0, 32.0, 0.0});

    const auto& stateRenderer = document.mapRenderer().stateBrushRenderer();
    CHECK(stateRenderer.highlightedBrushCount() == 0u);

    {
      auto tracker = controller.acceptMouseDrag(makeDragInput(ortho, p0));
      REQUIRE(tracker != nullptr);
      CHECK(tracker->update(makeDragInput(ortho, p1)));

      render::RenderContext ctx{
        testGl, render::RenderMode::Render2D, ortho, fontManager, shaderManager};
      render::RenderBatch batch{vboManager};
      tracker->render(makeDragInput(ortho, p1), ctx, batch);

      // leftBrush + centerBrush highlighted on GPU StateBrushRenderer!
      CHECK(stateRenderer.highlightedBrushCount() == 2u);

      // Cancel clears B9 highlights immediately
      tracker->cancel();
      CHECK(stateRenderer.highlightedBrushCount() == 0u);
    }

    {
      // Exceeding PictureDragThreshold clears per-brush B9 highlights for D6 tally fallback
      setPref(Preferences::PictureDragThreshold, 2);
      auto tracker = controller.acceptMouseDrag(makeDragInput(ortho, p0));
      REQUIRE(tracker != nullptr);
      tracker->update(makeDragInput(ortho, pAll));
      render::RenderContext ctx{
        testGl, render::RenderMode::Render2D, ortho, fontManager, shaderManager};
      render::RenderBatch batch{vboManager};
      tracker->render(makeDragInput(ortho, pAll), ctx, batch);
      CHECK(stateRenderer.highlightedBrushCount() == 0u);
      tracker->end(makeDragInput(ortho, pAll));
      CHECK(stateRenderer.highlightedBrushCount() == 0u);
      PreferenceManager::instance().resetToDefault(Preferences::PictureDragThreshold);
    }

    vboManager.destroyPendingVbos(testGl);
  }
}

} // namespace tb::ui

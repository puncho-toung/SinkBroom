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
#include "mdl/BezierPatch.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/PatchNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/GroupNode.h"
#include "mdl/Hit.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_NodeVisibility.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Picking.h"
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
#include "ui/SelectionTool.h"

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
    const auto overRight = toWindowPos(ortho, {96.0, 0.0, 0.0});

    // Holding Shift+Ctrl or Alt+Ctrl turns off marquee drag-selection
    for (const auto mod :
         {ModifierKeys::Shift | ModifierKeys::CtrlCmd,
          ModifierKeys::Alt | ModifierKeys::CtrlCmd})
    {
      CHECK(controller.acceptMouseDrag(makeDragInput(ortho, p0, mod)) == nullptr);
      CHECK(controller.acceptMouseDrag(makeDragInput(ortho, overRight, mod)) == nullptr);
    }

    // Ctrl+drag starting over a selectable brush is rejected (belongs to SelectionTool/Move)
    {
      auto ctrlOverBrush = makeDragInput(ortho, overRight, ModifierKeys::CtrlCmd);
      auto pr = mdl::PickResult::byDistance();
      pr.addHit(mdl::Hit{
        mdl::BrushNode::BrushHitType,
        10.0,
        rightBrush->logicalBounds().center(),
        mdl::BrushFaceHandle{rightBrush, 0u}});
      ctrlOverBrush.setPickResult(std::move(pr));
      CHECK(controller.acceptMouseDrag(ctrlOverBrush) == nullptr);
    }

    // Ctrl+drag starting on empty space starts an additive marquee drag (A3)
    {
      mdl::selectNodes(map, {rightBrush});
      auto ctrlAdd = controller.acceptMouseDrag(
        makeDragInput(ortho, p0, ModifierKeys::CtrlCmd));
      REQUIRE(ctrlAdd != nullptr);
      CHECK(ctrlAdd->update(makeDragInput(ortho, p1, ModifierKeys::CtrlCmd)));
      ctrlAdd->end(makeDragInput(ortho, p1, ModifierKeys::CtrlCmd));
      CHECK_THAT(
        map.selection().nodes,
        UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush, rightBrush}));
      mdl::deselectAll(map);
    }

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

    // Pressing Ctrl mid-drag on an active marquee does not switch Replace to Subtract
    {
      auto midCtrlTracker = controller.acceptMouseDrag(makeDragInput(ortho, p0));
      REQUIRE(midCtrlTracker != nullptr);
      midCtrlTracker->update(makeDragInput(ortho, p1));
      midCtrlTracker->modifierKeyChange(makeDragInput(ortho, p1, ModifierKeys::CtrlCmd));
      midCtrlTracker->end(makeDragInput(ortho, p1, ModifierKeys::CtrlCmd));
      CHECK_THAT(
        map.selection().nodes,
        UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush}));
      mdl::deselectAll(map);
    }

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

    // Alt+drag subtracts rightBrush cleanly
    auto subTracker =
      controller.acceptMouseDrag(makeDragInput(ortho, pRight0, ModifierKeys::Alt));
    REQUIRE(subTracker != nullptr);
    subTracker->update(makeDragInput(ortho, pRight1, ModifierKeys::Alt));
    subTracker->end(makeDragInput(ortho, pRight1, ModifierKeys::Alt));
    CHECK_THAT(
      map.selection().nodes,
      UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush}));

    // Holding Ctrl falls through to original SelectionTool click/paint selection
    {
      SelectionTool selectionTool{document};
      auto ctrlInput = makeDragInput(ortho, overRight, ModifierKeys::CtrlCmd);
      auto pr = mdl::PickResult::byDistance();
      mdl::pick(map, ctrlInput.pickRay(), pr);
      ctrlInput.setPickResult(std::move(pr));

      CHECK(controller.acceptMouseDrag(ctrlInput) == nullptr);
      auto paintTracker = selectionTool.acceptMouseDrag(ctrlInput);
      REQUIRE(paintTracker != nullptr);
      paintTracker->end(ctrlInput);
      CHECK_THAT(
        map.selection().nodes,
        UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush, rightBrush}));

      // Ctrl-click toggles rightBrush back off
      CHECK(selectionTool.mouseClick(ctrlInput));
      CHECK_THAT(
        map.selection().nodes,
        UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush}));
    }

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

  SECTION("Visible-only mode excludes occluded brushes in 3D while keeping 2D and partial/full-cover visibility")
  {
    auto persp = gl::PerspectiveCamera{};
    initTestPerspectiveCamera(persp);
    auto ortho = gl::OrthographicCamera{};
    initTestOrthoCamera(ortho);

    tool.setEnclose(false);
    tool.setVisibleOnly(true);

    const auto p0Persp = toWindowPos(persp, {-120.0, 0.0, -32.0});
    const auto p1Persp = toWindowPos(persp, {24.0, 0.0, 32.0});

    // centerBrush (y=[-16..16]) occludes occludedBackBrush (y=[64..96]) from camera at y=-256
    const auto visiblePersp = tool.evaluateNodes(persp, p0Persp, p1Persp);
    CHECK_THAT(
      visiblePersp, UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush}));

    // Controller drag also commits only visible brushes in 3D
    auto dragTracker = controller.acceptMouseDrag(makeDragInput(persp, p0Persp));
    REQUIRE(dragTracker != nullptr);
    dragTracker->update(makeDragInput(persp, p1Persp));
    dragTracker->end(makeDragInput(persp, p1Persp));
    CHECK_THAT(
      map.selection().nodes,
      UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush}));

    // Giant brush whose corners lie outside a small marquee centered over its visible face
    auto* giantWall = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-512, 200, -512}, {512, 232, 512}}, "mat")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {giantWall}}});

    const auto small0 = toWindowPos(persp, {36.0, 200.0, -4.0});
    const auto small1 = toWindowPos(persp, {44.0, 200.0, 4.0});
    const auto giantVisible = tool.evaluateNodes(persp, small0, small1);
    CHECK_THAT(giantVisible, UnorderedEquals(std::vector<mdl::Node*>{giantWall}));

    // 2D orthographic view ignores 3D occlusion filtering
    const auto p0Ortho = toWindowPos(ortho, {-120.0, -32.0, 0.0});
    const auto p1Ortho = toWindowPos(ortho, {24.0, 112.0, 0.0});
    const auto visibleOrtho = tool.evaluateNodes(ortho, p0Ortho, p1Ortho);
    CHECK_THAT(
      visibleOrtho,
      UnorderedEquals(
        std::vector<mdl::Node*>{leftBrush, centerBrush, occludedBackBrush}));

    // Visible-only also treats PatchNode walls as opaque occluders in 3D
    std::vector<mdl::BezierPatch::Point> wallCps;
    for (size_t r = 0u; r < 3u; ++r)
    {
      for (size_t c = 0u; c < 3u; ++c)
      {
        wallCps.emplace_back(
          -64.0 + static_cast<double>(c) * 64.0,
          24.0,
          -64.0 + static_cast<double>(r) * 64.0,
          0.0,
          0.0);
      }
    }
    auto* occPatch = new mdl::PatchNode{mdl::BezierPatch{3u, 3u, std::move(wallCps), "wall"}};
    mdl::removeNodes(map, {centerBrush});
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {occPatch}}});
    const auto visibleWithPatch = tool.evaluateNodes(persp, p0Persp, p1Persp);
    CHECK(std::ranges::find(visibleWithPatch, occludedBackBrush) == visibleWithPatch.end());

    PreferenceManager::instance().resetToDefault(Preferences::MarqueeSelectVisibleOnly);
    PreferenceManager::instance().resetToDefault(Preferences::MarqueeSelectEnclose);
  }

  SECTION("ToolInteractionPolicy gates plain drag when armed with selection, while Ctrl+drag works on empty space")
  {
    auto ortho = gl::OrthographicCamera{};
    initTestOrthoCamera(ortho);
    tool.setEnclose(false);

    const auto p0 = toWindowPos(ortho, {-120.0, -32.0, 0.0});
    const auto p1 = toWindowPos(ortho, {24.0, 32.0, 0.0});

    // Armed manipulation tool with a selected brush suppresses plain empty-space brush marquee
    auto armedPolicy = ToolInteractionPolicy{
      EmptySpaceClickPolicy::NoOpKeepArmed,
      EmptySpaceDragPolicy::ComponentLassoWhenSelected,
      true,
      false};
    auto policyController = MarqueeSelectToolController{
      tool, document, [&]() { return armedPolicy; }};

    mdl::selectNodes(map, {rightBrush});
    CHECK(policyController.acceptMouseDrag(makeDragInput(ortho, p0)) == nullptr);

    // Ctrl+drag on empty space still runs additive brush marquee
    auto ctrlTracker = policyController.acceptMouseDrag(
      makeDragInput(ortho, p0, ModifierKeys::CtrlCmd));
    REQUIRE(ctrlTracker != nullptr);
    CHECK(ctrlTracker->update(makeDragInput(ortho, p1, ModifierKeys::CtrlCmd)));
    ctrlTracker->end(makeDragInput(ortho, p1, ModifierKeys::CtrlCmd));
    CHECK_THAT(
      map.selection().nodes,
      UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush, rightBrush}));

    // Releasing Ctrl mid-drag during Ctrl+empty-space additive override does NOT downgrade to Replace
    mdl::deselectAll(map);
    mdl::selectNodes(map, {rightBrush});
    auto lockAddTracker = policyController.acceptMouseDrag(
      makeDragInput(ortho, p0, ModifierKeys::CtrlCmd));
    REQUIRE(lockAddTracker != nullptr);
    CHECK(lockAddTracker->update(makeDragInput(ortho, p1, ModifierKeys::CtrlCmd)));
    lockAddTracker->modifierKeyChange(makeDragInput(ortho, p1, ModifierKeys::None));
    lockAddTracker->end(makeDragInput(ortho, p1, ModifierKeys::None));
    CHECK_THAT(
      map.selection().nodes,
      UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush, rightBrush}));

    // Removing a node mid-drag safely purges cached pointers in MarqueeDragTracker
    mdl::deselectAll(map);
    auto liveDrag = controller.acceptMouseDrag(makeDragInput(ortho, p0));
    REQUIRE(liveDrag != nullptr);
    CHECK(liveDrag->update(makeDragInput(ortho, p1)));
    mdl::removeNodes(map, {leftBrush});
    CHECK_NOTHROW(liveDrag->end(makeDragInput(ortho, p1)));
    CHECK_THAT(
      map.selection().nodes,
      UnorderedEquals(std::vector<mdl::Node*>{centerBrush}));
    map.undoCommand();
    map.undoCommand();

    // Creation tool with blocksPlainViewportSelection + editorContext.blockSelection still allows Ctrl+drag
    mdl::deselectAll(map);
    mdl::selectNodes(map, {rightBrush});
    map.editorContext().setBlockSelection(true);
    armedPolicy.emptyDrag = EmptySpaceDragPolicy::ToolHandled;
    armedPolicy.blocksPlainViewportSelection = true;

    CHECK(policyController.acceptMouseDrag(makeDragInput(ortho, p0)) == nullptr);
    auto creationCtrlTracker = policyController.acceptMouseDrag(
      makeDragInput(ortho, p0, ModifierKeys::CtrlCmd));
    REQUIRE(creationCtrlTracker != nullptr);
    CHECK(creationCtrlTracker->update(makeDragInput(ortho, p1, ModifierKeys::CtrlCmd)));
    creationCtrlTracker->end(makeDragInput(ortho, p1, ModifierKeys::CtrlCmd));
    CHECK_THAT(
      map.selection().nodes,
      UnorderedEquals(std::vector<mdl::Node*>{leftBrush, centerBrush, rightBrush}));
    map.editorContext().setBlockSelection(false);
  }
}

} // namespace tb::ui

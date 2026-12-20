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

#include "gl/Camera.h"
#include "gl/FontManager.h"
#include "gl/PerspectiveCamera.h"
#include "gl/ShaderManager.h"
#include "gl/Shaders.h"
#include "gl/TestGl.h"
#include "gl/VboManager.h"
#include "mdl/BrushBooleanOps.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/Hit.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_NodeLocking.h"
#include "mdl/Map_NodeVisibility.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/PickResult.h"
#include "mdl/WorldNode.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "ui/BooleanTool.h"
#include "ui/BooleanToolController.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/SelectionTool.h"
#include "ui/ToolChain.h"

#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace tb::ui
{
namespace
{

mdl::BrushNode* addBox(
  mdl::Map& map,
  const vm::vec3d& min,
  const vm::vec3d& max,
  const std::string& material = "stone")
{
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
  auto* node = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{min, max}, material) | kdl::value()};
  REQUIRE(mdl::addNodes(map, {{&mdl::parentForNodes(map), {node}}}).size() == 1u);
  return node;
}

std::vector<mdl::BrushNode*> layerBrushes(const mdl::Map& map)
{
  auto result = std::vector<mdl::BrushNode*>{};
  for (auto* child : map.worldNode().defaultLayer()->children())
  {
    if (auto* brushNode = dynamic_cast<mdl::BrushNode*>(child))
    {
      result.push_back(brushNode);
    }
  }
  return result;
}

double totalVolume(const std::vector<mdl::BrushNode*>& brushes)
{
  double v = 0.0;
  for (const auto* b : brushes)
  {
    v += mdl::brushVolume(b->brush());
  }
  return v;
}

InputState makeHoverState(
  mdl::BrushNode* hitBrush,
  const float x = 100.0f,
  const float y = 100.0f,
  const ModifierKeyState mods = ModifierKeys::None)
{
  InputState state{x, y};
  state.setModifierKeys(mods);
  mdl::PickResult pickResult;
  if (hitBrush != nullptr)
  {
    pickResult.addHit(mdl::Hit{
      mdl::BrushNode::BrushHitType,
      10.0,
      hitBrush->logicalBounds().center(),
      mdl::BrushFaceHandle{hitBrush, 0u}});
  }
  state.setPickResult(std::move(pickResult));
  return state;
}

InputState makeClickState(
  mdl::BrushNode* hitBrush,
  const ModifierKeyState mods = ModifierKeys::None)
{
  auto state = makeHoverState(hitBrush, 100.0f, 100.0f, mods);
  state.mouseDown(MouseButtons::Left);
  return state;
}

} // namespace

TEST_CASE("BooleanTool.HoverPreviewCachingAndInvalidation")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();

  auto* src = addBox(map, {0, 0, 0}, {64, 64, 64});
  auto* overlap1 = addBox(map, {32, 0, 0}, {96, 64, 64});
  auto* overlap2 = addBox(map, {0, 32, 0}, {64, 96, 64});
  auto* disjoint = addBox(map, {200, 0, 0}, {264, 64, 64});

  BooleanTool tool{document, mdl::BrushBooleanOp::Subtract};
  BooleanToolController controller{tool};
  REQUIRE(tool.activate());

  // No selection: DeselectAll + BrushMarquee policy & no hover preview [M4]
  CHECK_FALSE(tool.hasSelectedBrushes());
  CHECK(tool.interactionPolicy().emptyClick == EmptySpaceClickPolicy::DeselectAll);
  CHECK(tool.interactionPolicy().emptyDrag == EmptySpaceDragPolicy::BrushMarquee);

  mdl::selectNodes(map, {src});
  CHECK(tool.hasSelectedBrushes());
  CHECK(tool.interactionPolicy().emptyClick == EmptySpaceClickPolicy::NoOpKeepArmed);
  CHECK(tool.interactionPolicy().emptyDrag == EmptySpaceDragPolicy::ToolHandled);

  // First hover over overlap1 builds preview once with a single CSG evaluation [H6]
  controller.mouseMove(makeHoverState(overlap1, 10.0f, 10.0f));
  CHECK(tool.hoveredTarget() == overlap1);
  CHECK(tool.overlapPreviewBrushCount() == 1u);
  CHECK(tool.previewRebuildCount() == 1u);
  CHECK(tool.overlapEvalCount() == 1u);

  // Subsequent mouseMove pixels over the SAME brush must do ZERO CSG & ZERO rebuilds [H6]
  controller.mouseMove(makeHoverState(overlap1, 12.0f, 14.0f));
  controller.mouseMove(makeHoverState(overlap1, 16.0f, 18.0f));
  CHECK(tool.hoveredTarget() == overlap1);
  CHECK(tool.previewRebuildCount() == 1u);
  CHECK(tool.overlapEvalCount() == 1u);

  // Moving to a different overlapping target rebuilds once with 1 CSG eval
  controller.mouseMove(makeHoverState(overlap2, 20.0f, 20.0f));
  CHECK(tool.hoveredTarget() == overlap2);
  CHECK(tool.overlapPreviewBrushCount() == 1u);
  CHECK(tool.previewRebuildCount() == 2u);
  CHECK(tool.overlapEvalCount() == 2u);

  // Hovering over a non-overlapping brush evaluates CSG once, then ZERO times on repeat moves [H6]
  controller.mouseMove(makeHoverState(disjoint, 30.0f, 30.0f));
  CHECK(tool.hoveredTarget() == nullptr);
  CHECK(tool.overlapPreviewBrushCount() == 0u);
  const size_t evalsAfterDisjoint = tool.overlapEvalCount();
  CHECK(evalsAfterDisjoint == 3u);
  controller.mouseMove(makeHoverState(disjoint, 31.0f, 31.0f));
  controller.mouseMove(makeHoverState(disjoint, 32.0f, 32.0f));
  CHECK(tool.overlapEvalCount() == evalsAfterDisjoint);

  // Hovering over an AABB-overlapping but volumetrically non-overlapping diagonal wedge
  // also executes ZERO extra CSG evaluations on repeat mouseMoves [H6]
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
  auto* wedge = new mdl::BrushNode{
    builder.createBrush(
      std::vector<vm::vec3d>{
        {32, 96, 0}, {96, 32, 0}, {96, 96, 0}, {32, 96, 64}, {96, 32, 64}, {96, 96, 64}},
      "stone")
    | kdl::value()};
  REQUIRE(mdl::addNodes(map, {{&mdl::parentForNodes(map), {wedge}}}).size() == 1u);
  controller.mouseMove(makeHoverState(wedge, 40.0f, 40.0f));
  CHECK(tool.hoveredTarget() == nullptr);
  const size_t evalsAfterWedge = tool.overlapEvalCount();
  controller.mouseMove(makeHoverState(wedge, 41.0f, 41.0f));
  controller.mouseMove(makeHoverState(wedge, 42.0f, 42.0f));
  CHECK(tool.overlapEvalCount() == evalsAfterWedge);

  // Modifier key held clears hover preview
  controller.mouseMove(makeHoverState(overlap1, 10.0f, 10.0f));
  REQUIRE(tool.hoveredTarget() == overlap1);
  controller.modifierKeyChange(makeHoverState(overlap1, 10.0f, 10.0f, ModifierKeys::Shift));
  CHECK(tool.hoveredTarget() == nullptr);

  // Esc (cancel) clears hover and returns false so tool exits to Select mode
  controller.mouseMove(makeHoverState(overlap1, 10.0f, 10.0f));
  REQUIRE(tool.hoveredTarget() == overlap1);
  CHECK_FALSE(controller.cancel());
  CHECK(tool.hoveredTarget() == nullptr);

  REQUIRE(tool.deactivate());
}

TEST_CASE("BooleanTool.InteractiveClickAndFallback")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();

  SECTION("Subtract interactive click carves clicked overlapping target")
  {
    auto* cutter = addBox(map, {32, 32, 0}, {96, 96, 64});
    auto* target = addBox(map, {0, 0, 0}, {64, 64, 64});
    mdl::selectNodes(map, {cutter});

    BooleanTool tool{document, mdl::BrushBooleanOp::Subtract};
    BooleanToolController controller{tool};
    REQUIRE(tool.activate());

    CHECK(controller.mouseClick(makeClickState(target)));
    const auto remaining = layerBrushes(map);
    const double expectedVol = (64.0 * 64.0 * 64.0) - (32.0 * 32.0 * 64.0);
    CHECK(totalVolume(remaining) == Catch::Approx(expectedVol).margin(1e-2));
    CHECK(tool.hoveredTarget() == nullptr);
  }

  SECTION("Union interactive click unions selected brush with clicked overlapping target")
  {
    auto* a = addBox(map, {0, 0, 0}, {64, 64, 64});
    auto* b = addBox(map, {32, 0, 0}, {96, 64, 64});
    mdl::selectNodes(map, {a});

    BooleanTool tool{document, mdl::BrushBooleanOp::Union};
    BooleanToolController controller{tool};
    REQUIRE(tool.activate());

    CHECK(controller.mouseClick(makeClickState(b)));
    const auto remaining = layerBrushes(map);
    REQUIRE(remaining.size() == 1u);
    CHECK(
      mdl::brushVolume(remaining.front()->brush())
      == Catch::Approx(96.0 * 64.0 * 64.0).margin(1e-2));
  }

  SECTION("Intersect interactive click intersects selected brush with clicked overlapping target")
  {
    auto* a = addBox(map, {0, 0, 0}, {64, 64, 64});
    auto* b = addBox(map, {32, 0, 0}, {96, 64, 64});
    mdl::selectNodes(map, {a});

    BooleanTool tool{document, mdl::BrushBooleanOp::Intersect};
    BooleanToolController controller{tool};
    REQUIRE(tool.activate());

    CHECK(controller.mouseClick(makeClickState(b)));
    const auto remaining = layerBrushes(map);
    REQUIRE(remaining.size() == 1u);
    CHECK(
      mdl::brushVolume(remaining.front()->brush())
      == Catch::Approx(32.0 * 64.0 * 64.0).margin(1e-2));
  }

  SECTION("Non-overlapping click falls through to SelectionTool swap, empty click is no-op")
  {
    auto* a = addBox(map, {0, 0, 0}, {64, 64, 64});
    auto* disjoint = addBox(map, {200, 0, 0}, {264, 64, 64});
    mdl::selectNodes(map, {a});

    BooleanTool tool{document, mdl::BrushBooleanOp::Subtract};
    REQUIRE(tool.activate());

    ToolChain chain;
    chain.append(std::make_unique<BooleanToolController>(tool));
    chain.append(std::make_unique<SelectionTool>(document));

    // Empty-space click is consumed as no-op and preserves selection
    CHECK(chain.mouseClick(makeClickState(nullptr)));
    REQUIRE(map.selection().brushes.size() == 1u);
    CHECK(map.selection().brushes.front() == a);

    // Click on non-overlapping brush falls through to SelectionTool and swaps selection
    CHECK(chain.mouseClick(makeClickState(disjoint)));
    REQUIRE(map.selection().brushes.size() == 1u);
    CHECK(map.selection().brushes.front() == disjoint);
  }

  SECTION("Rapid mouseDoubleClick on overlapping brush applies boolean instead of Select All [H5]")
  {
    auto* cutter = addBox(map, {32, 0, 0}, {96, 64, 64});
    auto* target1 = addBox(map, {0, 0, 0}, {64, 64, 64});
    auto* target2 = addBox(map, {64, 0, 0}, {128, 64, 64});
    auto* bystander = addBox(map, {300, 0, 0}, {364, 64, 64});
    mdl::selectNodes(map, {cutter});

    BooleanTool tool{document, mdl::BrushBooleanOp::Subtract};
    tool.setKeepSource(true);
    REQUIRE(tool.activate());

    ToolChain chain;
    chain.append(std::make_unique<BooleanToolController>(tool));
    chain.append(std::make_unique<SelectionTool>(document));

    // Rapid second click arriving as mouseDoubleClick carves target2 instead of selecting all
    CHECK(chain.mouseClick(makeClickState(target1)));
    CHECK(chain.mouseDoubleClick(makeClickState(target2)));

    // Keep Source retains only cutter selected (bystander must NOT be selected by Select All)
    REQUIRE(map.selection().brushes.size() == 1u);
    CHECK(map.selection().brushes.front() == cutter);
    CHECK_FALSE(bystander->selected());

    // Both target1 ([0,32]) and target2 ([96,128]) were carved while cutter + bystander remain
    const auto remaining = layerBrushes(map);
    CHECK(remaining.size() == 4u);
    const double expectedVol =
      (32.0 * 64.0 * 64.0) + (32.0 * 64.0 * 64.0) + (64.0 * 64.0 * 64.0)
      + (64.0 * 64.0 * 64.0);
    CHECK(totalVolume(remaining) == Catch::Approx(expectedVol).margin(1e-2));
  }
}

TEST_CASE("BooleanTool.ApplyToSelectionOrOverlapping")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();

  SECTION("Subtract Enter carves all overlapping brushes")
  {
    auto* cutter = addBox(map, {32, 0, 0}, {96, 64, 64});
    auto* left = addBox(map, {0, 0, 0}, {64, 64, 64});
    auto* right = addBox(map, {64, 0, 0}, {128, 64, 64});
    auto* untouched = addBox(map, {300, 0, 0}, {364, 64, 64});
    mdl::selectNodes(map, {cutter});

    BooleanTool tool{document, mdl::BrushBooleanOp::Subtract};
    REQUIRE(tool.activate());
    CHECK(tool.canApplyToSelection());
    CHECK(tool.applyToSelectionOrOverlapping());

    const auto remaining = layerBrushes(map);
    // left -> [0,32], right -> [96,128], untouched -> [300,364]
    CHECK(remaining.size() == 3u);
    const double expectedVol =
      (32.0 * 64.0 * 64.0) + (32.0 * 64.0 * 64.0) + (64.0 * 64.0 * 64.0);
    CHECK(totalVolume(remaining) == Catch::Approx(expectedVol).margin(1e-2));
    (void)left;
    (void)right;
    (void)untouched;
  }

  SECTION("Union Enter unions multi-selected brushes")
  {
    auto* a = addBox(map, {0, 0, 0}, {64, 64, 64});
    auto* b = addBox(map, {32, 0, 0}, {96, 64, 64});
    mdl::selectNodes(map, {a});

    BooleanTool tool{document, mdl::BrushBooleanOp::Union};
    REQUIRE(tool.activate());
    CHECK_FALSE(tool.canApplyToSelection());
    CHECK_FALSE(tool.applyToSelectionOrOverlapping());

    mdl::selectNodes(map, {b});
    CHECK(tool.canApplyToSelection());
    CHECK(tool.applyToSelectionOrOverlapping());
    CHECK(layerBrushes(map).size() == 1u);
  }

  SECTION("Intersect Enter intersects multi-selected brushes")
  {
    auto* a = addBox(map, {0, 0, 0}, {64, 64, 64});
    auto* b = addBox(map, {32, 0, 0}, {96, 64, 64});
    mdl::selectNodes(map, {a, b});

    BooleanTool tool{document, mdl::BrushBooleanOp::Intersect};
    REQUIRE(tool.activate());
    CHECK(tool.canApplyToSelection());
    CHECK(tool.applyToSelectionOrOverlapping());

    const auto remaining = layerBrushes(map);
    REQUIRE(remaining.size() == 1u);
    CHECK(
      mdl::brushVolume(remaining.front()->brush())
      == Catch::Approx(32.0 * 64.0 * 64.0).margin(1e-2));
  }
}

TEST_CASE("BooleanTool.DanglingTargetSafety")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();

  auto* src = addBox(map, {0, 0, 0}, {64, 64, 64});
  auto* targetDelete = addBox(map, {32, 0, 0}, {96, 64, 64});
  auto* targetLock = addBox(map, {0, 32, 0}, {64, 96, 64});
  auto* targetHide = addBox(map, {0, 0, 32}, {64, 64, 96});
  mdl::selectNodes(map, {src});

  BooleanTool tool{document, mdl::BrushBooleanOp::Subtract};
  BooleanToolController controller{tool};
  REQUIRE(tool.activate());

  // Delete hovered target
  controller.mouseMove(makeHoverState(targetDelete));
  REQUIRE(tool.hoveredTarget() == targetDelete);
  mdl::removeNodes(map, {targetDelete});
  CHECK(tool.hoveredTarget() == nullptr);
  CHECK(tool.overlapPreviewBrushCount() == 0u);

  // Lock hovered target
  controller.mouseMove(makeHoverState(targetLock));
  REQUIRE(tool.hoveredTarget() == targetLock);
  mdl::lockNodes(map, {targetLock});
  CHECK(tool.hoveredTarget() == nullptr);
  CHECK(tool.overlapPreviewBrushCount() == 0u);

  // Hide hovered target
  controller.mouseMove(makeHoverState(targetHide));
  REQUIRE(tool.hoveredTarget() == targetHide);
  mdl::hideNodes(map, {targetHide});
  CHECK(tool.hoveredTarget() == nullptr);
  CHECK(tool.overlapPreviewBrushCount() == 0u);

  REQUIRE(tool.deactivate());
}

TEST_CASE("BooleanTool.RenderBatchAndDeactivateLifecycle")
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

  auto* src = addBox(map, {0, 0, 0}, {64, 64, 64});
  auto* overlap = addBox(map, {32, 0, 0}, {96, 64, 64});
  mdl::selectNodes(map, {src});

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
    gl::Camera::Viewport{0, 0, 800, 600},
    vm::vec3f{48.0f, -200.0f, 32.0f},
    vm::vec3f{0.0f, 1.0f, 0.0f},
    vm::vec3f{0.0f, 0.0f, 1.0f}};

  for (const auto op : {
         mdl::BrushBooleanOp::Subtract,
         mdl::BrushBooleanOp::Union,
         mdl::BrushBooleanOp::Intersect})
  {
    BooleanTool tool{document, op};
    BooleanToolController controller{tool};
    REQUIRE(tool.activate());

    controller.mouseMove(makeHoverState(overlap));
    REQUIRE(tool.hoveredTarget() == overlap);
    REQUIRE(tool.overlapPreviewBrushCount() == 1u);

    {
      render::RenderContext ctx{
        testGl, render::RenderMode::Render3D, cam, fontManager, shaderManager};
      render::RenderBatch batch{vboManager};
      controller.render(makeHoverState(overlap), ctx, batch);
      batch.render(ctx);
    }
    vboManager.destroyPendingVbos(testGl);

    REQUIRE(tool.deactivate());
    CHECK(tool.hoveredTarget() == nullptr);
    CHECK(tool.overlapPreviewBrushCount() == 0u);
    vboManager.destroyPendingVbos(testGl);
  }
}

} // namespace tb::ui

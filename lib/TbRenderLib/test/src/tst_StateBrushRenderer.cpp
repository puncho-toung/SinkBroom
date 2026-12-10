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

#include "TestPreferenceStore.h"
#include "base/PreferenceManager.h"
#include "gl/FontManager.h"
#include "gl/Material.h"
#include "gl/MockGl.h"
#include "gl/OrthographicCamera.h"
#include "gl/PerspectiveCamera.h"
#include "gl/ShaderManager.h"
#include "gl/Shaders.h"
#include "gl/TestUtils.h"
#include "gl/Texture.h"
#include "gl/VboManager.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/LockState.h"
#include "mdl/MapFormat.h"
#include "mdl/Tag.h"
#include "mdl/TagAttribute.h"
#include "mdl/VisibilityState.h"
#include "prefs/Preferences.h"
#include "render/BrushCellUtils.h"
#include "render/BrushStateTexture.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/StateBrushRenderer.h"

#include "kd/filesystem_utils.h"
#include "kd/result.h"
#include "kd/task_manager.h"

#include "vm/bbox.h"
#include "vm/mat_ext.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace tb::render
{
namespace
{

struct PreferenceManagerInstance
{
  PreferenceManagerInstance()
  {
    PreferenceManager::createInstance(std::make_unique<TestPreferenceStore>(), true);
  }

  ~PreferenceManagerInstance() { PreferenceManager::destroyInstance(); }
};

mdl::BrushNode makeCubeBrushNode(
  gl::Material& material,
  const vm::vec3d& center = vm::vec3d{0, 0, 0},
  const vm::vec3d& halfExtents = vm::vec3d{32.0, 32.0, 32.0})
{
  const auto worldBounds = vm::bbox3d{131072.0};
  auto builder = mdl::BrushBuilder{mdl::MapFormat::Standard, worldBounds};
  const auto bounds = vm::bbox3d{center - halfExtents, center + halfExtents};
  auto brush = builder.createCuboid(bounds, "material") | kdl::value();
  for (auto& face : brush.faces())
  {
    face.setMaterial(&material);
  }
  return mdl::BrushNode{std::move(brush)};
}

struct ShaderMockHarness
{
  kdl::tmp_file tmpFile;
  gl::MockGl gl;
  gl::VboManager vboManager;
  gl::ShaderManager shaderManager;
  gl::FontManager fontManager;

  std::unordered_map<GLint, std::string> locationToName;
  std::unordered_map<std::string, GLint> lastUniformInt;
  std::unordered_map<std::string, GLfloat> lastUniformFloat;
  std::unordered_map<std::string, vm::vec3f> lastUniformVec3;
  std::vector<GLint> fadeSelectedHistory;
  std::vector<GLfloat> alphaFuncThresholdsDrawn;
  std::vector<int> passFiltersDrawn;
  std::vector<int> edgePassesDrawn;

  int drawElementsCount = 0;
  int drawArraysCount = 0;
  int multiDrawArraysCount = 0;
  int texImageCount = 0;
  int texSubImageCount = 0;
  int lastSubImageRowCount = 0;
  std::vector<GLuint> deletedTextureIds;

  ShaderMockHarness()
    : shaderManager{[this](const std::filesystem::path&) { return tmpFile.path(); }}
    , fontManager{[](const auto& path) { return path; }}
  {
    {
      auto ofs = std::ofstream{tmpFile.path()};
      ofs << "void main() {}\n";
    }

    gl::installVboSupport(gl);
    gl::installTextureUploadSupport(gl);
    gl::installShaderCompileSupport(gl);

    gl.onDeleteTextures = [&](const GLsizei n, const GLuint* textures) {
      for (GLsizei i = 0; i < n; ++i)
      {
        deletedTextureIds.push_back(textures[i]);
      }
    };
    gl.onTexImage2D =
      [&](GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const GLvoid*) {
        ++texImageCount;
      };
    gl.onTexSubImage2D = [&](
                           GLenum,
                           GLint,
                           GLint,
                           GLint,
                           GLsizei,
                           const GLsizei height,
                           GLenum,
                           GLenum,
                           const GLvoid*) {
      ++texSubImageCount;
      lastSubImageRowCount = height;
    };

    gl.onGetUniformLocation = [&, nextLoc = GLint{1}](
                                GLuint, const GLchar* name) mutable -> GLint {
      for (const auto& [loc, existing] : locationToName)
      {
        if (existing == name)
        {
          return loc;
        }
      }
      const auto loc = nextLoc++;
      locationToName[loc] = name;
      return loc;
    };
    gl.onGetAttribLocation = [nextAttr = GLint{1}](GLuint, const GLchar*) mutable {
      return nextAttr++;
    };

    gl.onUniform1i = [&](const GLint location, const GLint value) {
      const auto& name = locationToName.at(location);
      lastUniformInt[name] = value;
      if (name == "FadeSelectedEdges")
      {
        fadeSelectedHistory.push_back(value);
      }
    };
    gl.onUniform1f = [&](const GLint location, const GLfloat value) {
      const auto& name = locationToName.at(location);
      lastUniformFloat[name] = value;
    };
    gl.onUniform3f =
      [&](const GLint location, const GLfloat v0, const GLfloat v1, const GLfloat v2) {
        const auto& name = locationToName.at(location);
        lastUniformVec3[name] = vm::vec3f{v0, v1, v2};
      };
    gl.onUniform4f = [](GLint, GLfloat, GLfloat, GLfloat, GLfloat) {};
    gl.onUniformMatrix3fv = [](GLint, GLsizei, GLboolean, const GLfloat*) {};
    gl.onUniformMatrix4fv = [](GLint, GLsizei, GLboolean, const GLfloat*) {};

    gl.onUseProgram = [](GLuint) {};
    gl.onGetIntegerv = [](const GLenum pname, GLint* params) {
      if (pname == GL_CURRENT_PROGRAM)
      {
        *params = GLint{1};
      }
    };
    gl.onEnable = [](GLenum) {};
    gl.onDisable = [](GLenum) {};
    gl.onActiveTexture = [](GLenum) {};
    gl.onMatrixMode = [](GLenum) {};
    gl.onLoadMatrixd = [](const GLdouble*) {};
    gl.onLoadMatrixf = [](const GLfloat*) {};
    gl.onVertexPointer = [](GLint, GLenum, GLsizei, const GLvoid*) {};
    gl.onNormalPointer = [](GLenum, GLsizei, const GLvoid*) {};
    gl.onTexCoordPointer = [](GLint, GLenum, GLsizei, const GLvoid*) {};
    gl.onEnableClientState = [](GLenum) {};
    gl.onDisableClientState = [](GLenum) {};
    gl.onClientActiveTexture = [](GLenum) {};
    gl.onEnableVertexAttribArray = [](GLuint) {};
    gl.onDisableVertexAttribArray = [](GLuint) {};
    gl.onVertexAttribPointer = [](GLuint, GLint, GLenum, GLboolean, GLsizei, const void*) {};
    gl.onDepthMask = [](GLboolean) {};
    gl.onDepthRange = [](GLclampd, GLclampd) {};
    gl.onLineWidth = [](GLfloat) {};

    gl.onDrawElements = [&](GLenum mode, GLsizei, GLenum, const void*) {
      ++drawElementsCount;
      if (mode == GL_TRIANGLES)
      {
        if (const auto it = lastUniformFloat.find("AlphaFuncThreshold");
            it != lastUniformFloat.end())
        {
          alphaFuncThresholdsDrawn.push_back(it->second);
        }
        if (const auto it = lastUniformInt.find("PassFilter"); it != lastUniformInt.end())
        {
          passFiltersDrawn.push_back(it->second);
        }
      }
      else if (mode == GL_LINES)
      {
        if (const auto it = lastUniformInt.find("EdgePass"); it != lastUniformInt.end())
        {
          edgePassesDrawn.push_back(it->second);
        }
      }
    };
    gl.onDrawArrays = [&](GLenum, GLint, GLsizei) { ++drawArraysCount; };
    gl.onMultiDrawArrays =
      [&](GLenum, const GLint*, const GLsizei*, GLsizei) { ++multiDrawArraysCount; };

    REQUIRE(shaderManager.loadProgram(gl, gl::Shaders::FaceShader).is_success());
    REQUIRE(shaderManager.loadProgram(gl, gl::Shaders::EdgeShader).is_success());
    REQUIRE(shaderManager.loadProgram(gl, gl::Shaders::BrushFaceShader).is_success());
    REQUIRE(shaderManager.loadProgram(gl, gl::Shaders::BrushEdgeShader).is_success());
  }

  ~ShaderMockHarness() { vboManager.destroyPendingVbos(gl); }

  void resetCounts()
  {
    drawElementsCount = 0;
    drawArraysCount = 0;
    multiDrawArraysCount = 0;
    alphaFuncThresholdsDrawn.clear();
    passFiltersDrawn.clear();
    edgePassesDrawn.clear();
    fadeSelectedHistory.clear();
  }
};

} // namespace

TEST_CASE("BrushCellUtils")
{
  CHECK(
    cellCoordForBounds(vm::bbox3d{{0.0, 0.0, 0.0}, {100.0, 100.0, 100.0}})
    == BrushCellCoord{0, 0, 0});
  CHECK(
    cellCoordForBounds(vm::bbox3d{{-100.0, -100.0, -100.0}, {-10.0, -10.0, -10.0}})
    == BrushCellCoord{-1, -1, -1});
  CHECK(
    cellCoordForBounds(vm::bbox3d{{4096.0, 0.0, 0.0}, {4200.0, 64.0, 64.0}})
    == BrushCellCoord{2, 0, 0});

  const float wallScale =
    computeBrushEdgeScale(vm::bbox3d{{0.0, 0.0, 0.0}, {1024.0, 16.0, 128.0}});
  CHECK(wallScale == Catch::Approx(512.0f));

  for (const float v : {1.0f, 32.0f, 128.0f, 1024.0f, 16384.0f, 65536.0f})
  {
    const uint8_t enc = encodeBrushEdgeScale(v);
    const float dec = decodeBrushEdgeScale(enc);
    CHECK(dec == Catch::Approx(v).epsilon(0.05));
  }
}

TEST_CASE("BrushStateTexture")
{
  auto harness = ShaderMockHarness{};
  {
    BrushStateTexture tex;
    const auto s0 = tex.allocateSlot();
    const auto s1 = tex.allocateSlot();
    CHECK(s0 == 0u);
    CHECK(s1 == 1u);

    tex.setSlot(s0, BrushStateTexture::Texel{BrushStateTexture::StateDefault, 255, 64, 255});
    tex.prepare(harness.gl, harness.vboManager);
    CHECK(harness.texImageCount == 1);
    CHECK(harness.texSubImageCount == 0);
    CHECK(!tex.dirty());

    // Editing 1 slot marks only row 0 dirty -> texSubImage2D of 1 row
    tex.setSlot(
      s1, BrushStateTexture::Texel{BrushStateTexture::StateSelected, 255, 64, 255});
    CHECK(tex.dirty());
    tex.prepare(harness.gl, harness.vboManager);
    CHECK(harness.texImageCount == 1);
    CHECK(harness.texSubImageCount == 1);
    CHECK(harness.lastSubImageRowCount == 1);
    CHECK(!tex.dirty());

    // Freeing and reallocating reuses slot
    tex.freeSlot(s0);
    CHECK(tex.allocateSlot() == s0);

    // Growing beyond first row (2048 slots) triggers full texImage2D upload on next
    // prepare
    for (uint32_t i = 0; i < 2048; ++i)
    {
      (void)tex.allocateSlot();
    }
    tex.prepare(harness.gl, harness.vboManager);
    CHECK(harness.texImageCount == 2);
  }

  // Texture id queued for deferred delete in ~BrushStateTexture
  CHECK(harness.deletedTextureIds.empty());
  harness.vboManager.destroyPendingVbos(harness.gl);
  CHECK(harness.deletedTextureIds.size() == 1u);
}

TEST_CASE("StateBrushRenderer")
{
  auto prefs = PreferenceManagerInstance{};
  auto harness = ShaderMockHarness{};

  auto opaqueMat =
    gl::Material{"opaque", createTextureResource(gl::Texture{4, 4})};
  auto blendMat =
    gl::Material{"blend", createTextureResource(gl::Texture{4, 4})};
  blendMat.setBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

  auto camera = gl::PerspectiveCamera{
    90.0f,
    1.0f,
    262144.0f,
    gl::Camera::Viewport{0, 0, 1000, 1000},
    vm::vec3f{0.0f, 0.0f, 0.0f},
    vm::vec3f{1.0f, 0.0f, 0.0f},
    vm::vec3f{0.0f, 0.0f, 1.0f}};

  mdl::EditorContext editorContext;

  SECTION("B9 selection, lock, visibility, overlay-hide and marquee highlight update state with zero VBO rebuilds")
  {
    auto taskManager = kdl::task_manager{2};
    StateBrushRenderer renderer{editorContext, &taskManager};

    auto b0 = makeCubeBrushNode(opaqueMat, vm::vec3d{500.0, 0.0, 0.0});
    auto b1 = makeCubeBrushNode(opaqueMat, vm::vec3d{5000.0, 0.0, 0.0});
    renderer.addBrush(b0);
    renderer.addBrush(b1);
    REQUIRE(!renderer.valid());
    renderer.validate();
    REQUIRE(renderer.valid());

    const auto baselineValidations = renderer.vboValidationCount();
    CHECK(baselineValidations == 2u);

    auto renderOnce = [&]() {
      RenderContext ctx{
        harness.gl,
        RenderMode::Render3D,
        camera,
        harness.fontManager,
        harness.shaderManager};
      RenderBatch batch{harness.vboManager};
      renderer.renderOpaqueAndStaticEdges(ctx, batch);
      renderer.renderSelectedEdges(ctx, batch);
      renderer.renderTransparent(ctx, batch);
      batch.render(ctx);
    };

    renderOnce();
    CHECK(harness.texImageCount == 1);

    // Toggle selection on b0: zero VBO rebuilds, incremental texSubImage2D upload
    b0.select();
    renderer.updateBrushState(b0);
    CHECK(renderer.valid());
    CHECK(renderer.vboValidationCount() == baselineValidations);
    CHECK(renderer.selectedBrushCount() == 1u);
    renderOnce();
    CHECK(harness.texSubImageCount >= 1);

    // Toggle lock on b1: zero VBO rebuilds
    b1.setLockState(mdl::LockState::Locked);
    renderer.updateBrushState(b1);
    CHECK(renderer.valid());
    CHECK(renderer.vboValidationCount() == baselineValidations);

    // Toggle visibility hide on b1: zero VBO rebuilds
    b1.setVisibilityState(mdl::VisibilityState::Hidden);
    renderer.updateBrushState(b1);
    CHECK(renderer.valid());
    CHECK(renderer.vboValidationCount() == baselineValidations);

    // Toggle R E4 overlay hidden + ES-SEL marquee highlight on b0 / b1: zero VBO rebuilds
    renderer.setBrushOverlayHidden(b0, true);
    b1.setVisibilityState(mdl::VisibilityState::Shown);
    b1.setLockState(mdl::LockState::Unlocked);
    renderer.updateBrushState(b1);
    renderer.setBrushHighlighted(b1, true);
    CHECK(renderer.valid());
    CHECK(renderer.vboValidationCount() == baselineValidations);
    CHECK(renderer.highlightedBrushCount() == 1u);

    renderer.clearBrushOverlayHidden();
    renderer.clearBrushHighlights();
    CHECK(renderer.valid());
    CHECK(renderer.vboValidationCount() == baselineValidations);
    CHECK(renderer.highlightedBrushCount() == 0u);
  }

  SECTION("R B5 drag preview pulls off-screen cell into frustum and sets D5 UV shift uniforms")
  {
    StateBrushRenderer renderer{editorContext};
    // Off-screen behind camera (-4000, 0, 0)
    auto brush = makeCubeBrushNode(opaqueMat, vm::vec3d{-4000.0, 0.0, 0.0});
    brush.select();
    renderer.addBrush(brush);
    renderer.validate();

    RenderContext ctx{
      harness.gl,
      RenderMode::Render3D,
      camera,
      harness.fontManager,
      harness.shaderManager};

    // Static: culled completely -> 0 draw calls
    harness.resetCounts();
    {
      RenderBatch batch{harness.vboManager};
      renderer.renderOpaqueAndStaticEdges(ctx, batch);
      renderer.renderSelectedEdges(ctx, batch);
      batch.render(ctx);
    }
    CHECK(harness.drawElementsCount == 0);

    // Drag preview moves brush +6000 along X -> +2000 (in front of camera!), lock OFF -> UV shift ON
    const auto delta = vm::vec3d{6000.0, 0.0, 0.0};
    renderer.setDragPreview(vm::translation_matrix(delta), false);
    harness.resetCounts();
    {
      RenderBatch batch{harness.vboManager};
      renderer.renderOpaqueAndStaticEdges(ctx, batch);
      renderer.renderSelectedEdges(ctx, batch);
      batch.render(ctx);
    }
    CHECK(harness.drawElementsCount > 0);
    CHECK(harness.lastUniformInt["DragActive"] == 1);
    CHECK(harness.lastUniformInt["ShiftDragUv"] == 1);
    CHECK(harness.lastUniformVec3["DragTranslation"] == vm::vec3f{6000.0f, 0.0f, 0.0f});

    // Lock ON disables ShiftDragUv
    renderer.setDragPreview(vm::translation_matrix(delta), true);
    {
      RenderBatch batch{harness.vboManager};
      renderer.renderOpaqueAndStaticEdges(ctx, batch);
      batch.render(ctx);
    }
    CHECK(harness.lastUniformInt["ShiftDragUv"] == 0);

    // Rotation disables ShiftDragUv
    renderer.setDragPreview(
      vm::translation_matrix(delta) * vm::rotation_matrix(0.0, 0.0, 0.5), false);
    {
      RenderBatch batch{harness.vboManager};
      renderer.renderOpaqueAndStaticEdges(ctx, batch);
      batch.render(ctx);
    }
    CHECK(harness.lastUniformInt["ShiftDragUv"] == 0);
  }

  SECTION("D2 whole-cell CPU edge skip and FadeSelectedEdges threshold")
  {
    StateBrushRenderer renderer{editorContext};
    // Far away at x = 100,000 -> viewportFrustumDistance = 500 -> 64 * (500 / 100000) = 0.32 px < 1.5
    auto smallFarBrush =
      makeCubeBrushNode(opaqueMat, vm::vec3d{100000.0, 0.0, 0.0}, vm::vec3d{32, 32, 32});
    renderer.addBrush(smallFarBrush);
    renderer.validate();

    RenderContext ctx{
      harness.gl,
      RenderMode::Render3D,
      camera,
      harness.fontManager,
      harness.shaderManager};

    harness.resetCounts();
    {
      RenderBatch batch{harness.vboManager};
      renderer.renderOpaqueAndStaticEdges(ctx, batch);
      batch.render(ctx);
    }
    // Faces draw, static small-brush cell edges skipped cleanly
    CHECK(harness.passFiltersDrawn == std::vector<int>{0});
    CHECK(harness.edgePassesDrawn.empty());

    // Below EdgeFadeSelectedThreshold: selected edges do NOT fade and draw even when
    // showEdges is false
    PreferenceManager::instance().set(Preferences::EdgeFadeSelectedThreshold, 2);
    smallFarBrush.select();
    renderer.updateBrushState(smallFarBrush);

    harness.resetCounts();
    {
      ctx.setShowEdges(false);
      RenderBatch batch{harness.vboManager};
      renderer.renderSelectedEdges(ctx, batch);
      batch.render(ctx);
      ctx.setShowEdges(true);
    }
    CHECK(harness.edgePassesDrawn == std::vector<int>{2, 1});
    REQUIRE(!harness.fadeSelectedHistory.empty());
    CHECK(harness.fadeSelectedHistory.back() == 0);

    // Above EdgeFadeSelectedThreshold: far small selected cell skips edge draw on CPU!
    PreferenceManager::instance().set(Preferences::EdgeFadeSelectedThreshold, 0);
    harness.resetCounts();
    {
      RenderBatch batch{harness.vboManager};
      renderer.renderSelectedEdges(ctx, batch);
      batch.render(ctx);
    }
    CHECK(harness.edgePassesDrawn.empty());
  }

  SECTION("D3 2D zoomed-out cell silhouettes batch via DirectEdgeRenderer")
  {
    StateBrushRenderer renderer{editorContext};
    auto b1 = makeCubeBrushNode(opaqueMat, vm::vec3d{100.0, 0.0, 0.0}, vm::vec3d{64, 64, 64});
    auto b2 =
      makeCubeBrushNode(opaqueMat, vm::vec3d{5000.0, 0.0, 0.0}, vm::vec3d{64, 64, 64});
    auto offscreen =
      makeCubeBrushNode(opaqueMat, vm::vec3d{90000.0, 0.0, 0.0}, vm::vec3d{64, 64, 64});
    renderer.addBrush(b1);
    renderer.addBrush(b2);
    renderer.addBrush(offscreen);
    renderer.validate();

    auto orthoCam = gl::OrthographicCamera{
      1.0f,
      65536.0f,
      gl::Camera::Viewport{0, 0, 1000, 1000},
      vm::vec3f{2500.0f, 0.0f, 4096.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};
    // zoom = 0.01 -> zoomed width = 100,000 -> b1 and b2 inside, offscreen (90k) outside;
    // maxBrushEdgeScale = 128 * 0.01 = 1.28 < 2.0 px -> batched cell outlines!
    orthoCam.setZoom(0.01f);

    RenderContext ctx{
      harness.gl,
      RenderMode::Render2D,
      orthoCam,
      harness.fontManager,
      harness.shaderManager};

    harness.resetCounts();
    {
      RenderBatch batch{harness.vboManager};
      renderer.renderOpaqueAndStaticEdges(ctx, batch);
      batch.render(ctx);
    }
    // One batched DirectEdgeRenderer draw call covering the 2 visible cells (0 BrushEdgeShader drawElements calls)
    CHECK(harness.drawElementsCount == 0);
    CHECK(harness.drawArraysCount + harness.multiDrawArraysCount == 1);
  }

  SECTION("D1 back-to-front fade order and selected caulk drawn opaque in opaque pass")
  {
    auto caulkNear =
      gl::Material{"caulkNear", createTextureResource(gl::Texture{4, 4})};
    caulkNear.setAlphaFunc(gl::MaterialAlphaFunc::Compare::GreaterEqual, 0.25f);
    auto caulkFar =
      gl::Material{"caulkFar", createTextureResource(gl::Texture{4, 4})};
    caulkFar.setAlphaFunc(gl::MaterialAlphaFunc::Compare::GreaterEqual, 0.75f);

    StateBrushRenderer renderer{editorContext};
    renderer.setTransparencyAlpha(0.5f);

    auto transTag = mdl::Tag{"caulk", {mdl::TagAttributes::Transparency}};
    transTag.setIndex(0);

    auto nearBrush = makeCubeBrushNode(caulkNear, vm::vec3d{1000.0, 0.0, 0.0});
    auto farBrush = makeCubeBrushNode(caulkFar, vm::vec3d{5000.0, 0.0, 0.0});
    nearBrush.addTag(transTag);
    farBrush.addTag(transTag);
    renderer.addBrush(nearBrush);
    renderer.addBrush(farBrush);
    renderer.validate();

    RenderContext ctx{
      harness.gl,
      RenderMode::Render3D,
      camera,
      harness.fontManager,
      harness.shaderManager};

    // Unselected fade pass draws far cell (0.75) before near cell (0.25) with PassFilter=2
    harness.resetCounts();
    {
      RenderBatch batch{harness.vboManager};
      renderer.renderTransparent(ctx, batch);
      batch.render(ctx);
    }
    CHECK(harness.alphaFuncThresholdsDrawn == std::vector<GLfloat>{0.75f, 0.25f});
    CHECK(harness.passFiltersDrawn == std::vector<int>{2, 2});

    // Selected caulk brush draws in opaque pass with PassFilter=1 (OverrideAlpha=true)
    nearBrush.select();
    renderer.updateBrushState(nearBrush);
    harness.resetCounts();
    {
      RenderBatch batch{harness.vboManager};
      renderer.renderOpaqueAndStaticEdges(ctx, batch);
      batch.render(ctx);
    }
    CHECK(harness.passFiltersDrawn == std::vector<int>{1});

    // ClipTool hideSelection suppresses selected caulk and selected edges (only unselected
    // farBrush's static edges remain when showEdges is true)
    ctx.setHideSelection();
    harness.resetCounts();
    {
      RenderBatch batch{harness.vboManager};
      renderer.renderOpaqueAndStaticEdges(ctx, batch);
      renderer.renderSelectedEdges(ctx, batch);
      batch.render(ctx);
    }
    CHECK(harness.passFiltersDrawn.empty());
    CHECK(harness.edgePassesDrawn == std::vector<int>{0});

    ctx.setShowEdges(false);
    harness.resetCounts();
    {
      RenderBatch batch{harness.vboManager};
      renderer.renderOpaqueAndStaticEdges(ctx, batch);
      renderer.renderSelectedEdges(ctx, batch);
      batch.render(ctx);
    }
    CHECK(harness.drawElementsCount == 0);
  }

  SECTION("hideOccludedSelection suppresses EdgePass 2 in 3D")
  {
    StateBrushRenderer renderer{editorContext};
    auto selectedBrush =
      makeCubeBrushNode(opaqueMat, vm::vec3d::zero(), vm::vec3d{32, 32, 32});
    selectedBrush.select();
    renderer.addBrush(selectedBrush);
    renderer.validate();

    RenderContext ctx{
      harness.gl,
      RenderMode::Render3D,
      camera,
      harness.fontManager,
      harness.shaderManager};
    ctx.setShowEdges(true);

    harness.resetCounts();
    {
      RenderBatch batch{harness.vboManager};
      renderer.renderSelectedEdges(ctx, batch);
      batch.render(ctx);
    }
    CHECK(harness.edgePassesDrawn == std::vector<int>{2, 1});

    ctx.setHideOccludedSelection(true);
    harness.resetCounts();
    {
      RenderBatch batch{harness.vboManager};
      renderer.renderSelectedEdges(ctx, batch);
      batch.render(ctx);
    }
    CHECK(harness.edgePassesDrawn == std::vector<int>{1});
  }
}

} // namespace tb::render

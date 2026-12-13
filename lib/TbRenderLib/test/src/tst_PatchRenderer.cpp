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
#include "gl/ShaderManager.h"
#include "gl/Shaders.h"
#include "gl/TestUtils.h"
#include "gl/Texture.h"
#include "gl/VboManager.h"
#include "mdl/BezierPatch.h"
#include "mdl/EditorContext.h"
#include "mdl/PatchNode.h"
#include "mdl/Tag.h"
#include "mdl/TagAttribute.h"
#include "mdl/TagType.h"
#include "render/PatchRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"

#include "kd/filesystem_utils.h"
#include "kd/result.h"

#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <catch2/catch_test_macros.hpp>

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

mdl::PatchNode makeFlatPatchNode(gl::Material& material)
{
  // 3x3 flat quad on z = 0 facing +Z
  auto points = std::vector<mdl::BezierPatch::Point>{
    {0, 64, 0, 0, 0},
    {32, 64, 0, 0.5, 0},
    {64, 64, 0, 1, 0},
    {0, 32, 0, 0, 0.5},
    {32, 32, 0, 0.5, 0.5},
    {64, 32, 0, 1, 0.5},
    {0, 0, 0, 0, 1},
    {32, 0, 0, 0.5, 1},
    {64, 0, 0, 1, 1},
  };
  auto patch = mdl::BezierPatch{3u, 3u, std::move(points), material.name()};
  patch.setMaterial(&material);
  return mdl::PatchNode{std::move(patch)};
}

} // namespace

TEST_CASE("PatchRenderer opaque vs transparent pass and depth writes")
{
  auto preferenceManager = PreferenceManagerInstance{};

  auto tmpFile = kdl::tmp_file{};
  {
    auto ofs = std::ofstream{tmpFile.path()};
    ofs << "void main() {}\n";
  }

  auto gl = gl::MockGl{};
  gl::installVboSupport(gl);
  gl::installShaderCompileSupport(gl);

  auto locationToName = std::unordered_map<GLint, std::string>{};
  gl.onGetUniformLocation = [&, nextLocation = GLint{1}](
                              GLuint, const GLchar* name) mutable -> GLint {
    for (const auto& [location, existingName] : locationToName)
    {
      if (existingName == name)
      {
        return location;
      }
    }
    const auto location = nextLocation++;
    locationToName[location] = name;
    return location;
  };

  auto capturedAlphas = std::vector<GLfloat>{};
  auto drawnAlphas = std::vector<GLfloat>{};
  auto lastAlpha = GLfloat{1.0f};
  gl.onUniform1f = [&](const GLint location, const GLfloat value) {
    const auto& name = locationToName.at(location);
    if (name == "Alpha")
    {
      lastAlpha = value;
      capturedAlphas.push_back(value);
    }
  };
  gl.onUniform1i = [](GLint, GLint) {};
  gl.onUniform3f = [](GLint, GLfloat, GLfloat, GLfloat) {};
  gl.onUniform4f = [](GLint, GLfloat, GLfloat, GLfloat, GLfloat) {};

  auto useProgramCalls = 0;
  gl.onUseProgram = [&](const GLuint program) {
    if (program != 0u)
    {
      ++useProgramCalls;
    }
  };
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

  auto depthMaskCalls = std::vector<GLboolean>{};
  gl.onDepthMask = [&](const GLboolean flag) { depthMaskCalls.push_back(flag); };

  auto drawCallCount = 0;
  gl.onDrawElements = [&](GLenum, GLsizei, GLenum, const void*) {
    ++drawCallCount;
    drawnAlphas.push_back(lastAlpha);
  };

  auto vboManager = gl::VboManager{};
  auto shaderManager =
    gl::ShaderManager{[&](const std::filesystem::path&) { return tmpFile.path(); }};
  REQUIRE(shaderManager.loadProgram(gl, gl::Shaders::FaceShader).is_success());

  auto camera = gl::OrthographicCamera{};
  auto fontManager = gl::FontManager{[](const auto& path) { return path; }};
  auto renderContext =
    RenderContext{gl, RenderMode::Render3D, camera, fontManager, shaderManager};
  renderContext.setShowEdges(false);

  auto editorContext = mdl::EditorContext{};

  auto opaqueMaterial = gl::Material{"opaque", createTextureResource(gl::Texture{4, 4})};
  auto blendMaterial = gl::Material{"blend", createTextureResource(gl::Texture{4, 4})};
  blendMaterial.setBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

  SECTION(
    "opaque patch stays in opaque pass with depth writes enabled and Alpha == 1.0 even "
    "when TransparencyAlpha < 1.0 (default/locked map renderer setup)")
  {
    auto renderer = PatchRenderer{editorContext};
    renderer.setShowEdges(false);
    renderer.setTransparencyAlpha(0.4f);

    auto patchNode = makeFlatPatchNode(opaqueMaterial);
    renderer.addPatch(patchNode);

    auto opaqueBatch = RenderBatch{vboManager};
    renderer.renderOpaque(renderContext, opaqueBatch);
    opaqueBatch.render(renderContext);

    CHECK(drawCallCount == 1);
    CHECK(depthMaskCalls.empty());
    REQUIRE(drawnAlphas.size() == 1u);
    CHECK(drawnAlphas.front() == 1.0f);

    // Transparent pass draws nothing for an opaque patch
    auto transparentBatch = RenderBatch{vboManager};
    renderer.renderTransparent(renderContext, transparentBatch);
    transparentBatch.render(renderContext);

    CHECK(drawCallCount == 1);
  }

  SECTION("forced-transparent preview patch draws in transparent pass with configured alpha")
  {
    auto renderer = PatchRenderer{editorContext};
    renderer.setShowEdges(false);
    renderer.setForceTransparent(true);
    renderer.setTransparencyAlpha(0.5f);

    auto patchNode = makeFlatPatchNode(opaqueMaterial);
    renderer.addPatch(patchNode);

    auto opaqueBatch = RenderBatch{vboManager};
    renderer.renderOpaque(renderContext, opaqueBatch);
    opaqueBatch.render(renderContext);
    CHECK(drawCallCount == 0);

    auto transparentBatch = RenderBatch{vboManager};
    renderer.renderTransparent(renderContext, transparentBatch);
    transparentBatch.render(renderContext);

    CHECK(drawCallCount == 1);
    CHECK(depthMaskCalls == std::vector<GLboolean>{GL_FALSE, GL_TRUE});
    REQUIRE(drawnAlphas.size() == 1u);
    CHECK(drawnAlphas.front() == 0.5f);
  }

  SECTION("real-blend material patch draws in transparent pass with Alpha == 1.0")
  {
    auto renderer = PatchRenderer{editorContext};
    renderer.setShowEdges(false);
    renderer.setTransparencyAlpha(0.4f);

    auto patchNode = makeFlatPatchNode(blendMaterial);
    renderer.addPatch(patchNode);

    auto opaqueBatch = RenderBatch{vboManager};
    renderer.renderOpaque(renderContext, opaqueBatch);
    opaqueBatch.render(renderContext);
    CHECK(drawCallCount == 0);

    auto transparentBatch = RenderBatch{vboManager};
    renderer.renderTransparent(renderContext, transparentBatch);
    transparentBatch.render(renderContext);

    CHECK(drawCallCount == 1);
    CHECK(depthMaskCalls == std::vector<GLboolean>{GL_FALSE, GL_TRUE});
    REQUIRE(drawnAlphas.size() == 1u);
    CHECK(drawnAlphas.front() == 1.0f);
  }

  SECTION("patch tagged with Transparency attribute draws in transparent pass with fade alpha")
  {
    auto renderer = PatchRenderer{editorContext};
    renderer.setShowEdges(false);
    renderer.setTransparencyAlpha(0.4f);

    auto patchNode = makeFlatPatchNode(opaqueMaterial);
    auto transTag = mdl::Tag{"caulk", {mdl::TagAttributes::Transparency}};
    patchNode.addTag(transTag);
    renderer.addPatch(patchNode);

    auto opaqueBatch = RenderBatch{vboManager};
    renderer.renderOpaque(renderContext, opaqueBatch);
    opaqueBatch.render(renderContext);
    CHECK(drawCallCount == 0);

    auto transparentBatch = RenderBatch{vboManager};
    renderer.renderTransparent(renderContext, transparentBatch);
    transparentBatch.render(renderContext);

    CHECK(drawCallCount == 1);
    CHECK(depthMaskCalls == std::vector<GLboolean>{GL_FALSE, GL_TRUE});
    REQUIRE(drawnAlphas.size() == 1u);
    CHECK(drawnAlphas.front() == 0.4f);
  }

  SECTION("empty renderer performs zero shader activations and zero draw calls")
  {
    auto renderer = PatchRenderer{editorContext};
    renderer.setShowEdges(true);

    const int useProgramBefore = useProgramCalls;
    auto opaqueBatch = RenderBatch{vboManager};
    renderer.renderOpaque(renderContext, opaqueBatch);
    opaqueBatch.render(renderContext);

    auto transparentBatch = RenderBatch{vboManager};
    renderer.renderTransparent(renderContext, transparentBatch);
    transparentBatch.render(renderContext);

    CHECK(useProgramCalls == useProgramBefore);
    CHECK(drawCallCount == 0);
  }

  vboManager.destroyPendingVbos(gl);
}

} // namespace tb::render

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

#include "ui/LitViewportOverlay.h"

#include "gl/ActiveShader.h"
#include "gl/Camera.h"
#include "gl/GlInterface.h"
#include "gl/ShaderManager.h"
#include "gl/Shaders.h"
#include "lit/LitBackend.h"
#include "lit/LitDepthReprojection.h"
#include "render/RenderContext.h"

namespace tb::ui
{

void LitViewportOverlay::ensureTextures(
  gl::Gl& gl, const std::uint32_t width, const std::uint32_t height, const bool hasDepth)
{
  const bool sizeChanged = (width != m_texWidth || height != m_texHeight);

  if (m_colorTex == 0)
  {
    gl.genTextures(1, &m_colorTex);
  }
  if (hasDepth && m_depthTex == 0)
  {
    gl.genTextures(1, &m_depthTex);
  }

  if (sizeChanged)
  {
    gl.activeTexture(GL_TEXTURE0);
    gl.bindTexture(GL_TEXTURE_2D, m_colorTex);
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.texImage2D(
      GL_TEXTURE_2D,
      0,
      GL_RGBA8,
      static_cast<GLsizei>(width),
      static_cast<GLsizei>(height),
      0,
      GL_RGBA,
      GL_UNSIGNED_BYTE,
      nullptr);

    m_depthAllocated = false;
    m_texWidth = width;
    m_texHeight = height;
    m_lastUploadedSeq = 0;
  }

  if (hasDepth && !m_depthAllocated)
  {
    // Drain stale GL error before probing GL_R32F vs GL_LUMINANCE32F_ARB
    while (gl.getError() != GL_NO_ERROR) {}

    gl.activeTexture(GL_TEXTURE1);
    gl.bindTexture(GL_TEXTURE_2D, m_depthTex);
    // Reversed-Z depth MUST use GL_NEAREST to prevent silhouette halo interpolation
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    if (!m_useLuminanceDepthFallback)
    {
      gl.texImage2D(
        GL_TEXTURE_2D,
        0,
        GL_R32F,
        static_cast<GLsizei>(width),
        static_cast<GLsizei>(height),
        0,
        GL_RED,
        GL_FLOAT,
        nullptr);
      if (gl.getError() != GL_NO_ERROR)
      {
        m_useLuminanceDepthFallback = true;
      }
    }

    if (m_useLuminanceDepthFallback)
    {
      gl.texImage2D(
        GL_TEXTURE_2D,
        0,
        GL_LUMINANCE32F_ARB,
        static_cast<GLsizei>(width),
        static_cast<GLsizei>(height),
        0,
        GL_LUMINANCE,
        GL_FLOAT,
        nullptr);
      while (gl.getError() != GL_NO_ERROR) {}
    }

    m_depthAllocated = true;
  }
}

bool LitViewportOverlay::draw(
  render::RenderContext& renderContext, const lit::LitFrameView& frame)
{
  if (frame.width == 0 || frame.height == 0 || frame.colorRgba == nullptr)
  {
    return false;
  }
  if (!renderContext.shaderManager().hasProgram(gl::Shaders::LitCompositeShader))
  {
    return false;
  }

  auto& gl = renderContext.gl();
  const bool hasDepth = (frame.depthR32F != nullptr);

  ensureTextures(gl, frame.width, frame.height, hasDepth);

  if (frame.frameSeq == 0 || frame.frameSeq != m_lastUploadedSeq)
  {
    gl.pixelStorei(GL_UNPACK_ALIGNMENT, 1);

    // Upload color
    const GLint colorRowPixels =
      (frame.colorPitch >= frame.width * 4u)
        ? static_cast<GLint>(frame.colorPitch / 4u)
        : static_cast<GLint>(frame.width);
    gl.pixelStorei(GL_UNPACK_ROW_LENGTH, colorRowPixels);
    gl.activeTexture(GL_TEXTURE0);
    gl.bindTexture(GL_TEXTURE_2D, m_colorTex);
    gl.texSubImage2D(
      GL_TEXTURE_2D,
      0,
      0,
      0,
      static_cast<GLsizei>(frame.width),
      static_cast<GLsizei>(frame.height),
      GL_RGBA,
      GL_UNSIGNED_BYTE,
      frame.colorRgba);

    // Upload depth
    if (hasDepth)
    {
      const GLint depthRowPixels =
        (frame.depthPitch >= frame.width * sizeof(float))
          ? static_cast<GLint>(frame.depthPitch / sizeof(float))
          : static_cast<GLint>(frame.width);
      gl.pixelStorei(GL_UNPACK_ROW_LENGTH, depthRowPixels);
      gl.activeTexture(GL_TEXTURE1);
      gl.bindTexture(GL_TEXTURE_2D, m_depthTex);
      gl.texSubImage2D(
        GL_TEXTURE_2D,
        0,
        0,
        0,
        static_cast<GLsizei>(frame.width),
        static_cast<GLsizei>(frame.height),
        m_useLuminanceDepthFallback ? GL_LUMINANCE : GL_RED,
        GL_FLOAT,
        frame.depthR32F);
    }

    gl.pixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    gl.pixelStorei(GL_UNPACK_ALIGNMENT, 4);
    m_lastUploadedSeq = frame.frameSeq;
  }

  const auto& cam = renderContext.camera();
  const auto reproject = lit::computeDepthReprojectParams(
    cam.nearPlane(), cam.farPlane(), frame.effectiveZNear);

  gl.disable(GL_BLEND);
  gl.disable(GL_CULL_FACE);
  gl.enable(GL_DEPTH_TEST);
  gl.depthMask(GL_TRUE);
  gl.depthFunc(GL_ALWAYS);

  gl.activeTexture(GL_TEXTURE0);
  gl.bindTexture(GL_TEXTURE_2D, m_colorTex);
  if (hasDepth)
  {
    gl.activeTexture(GL_TEXTURE1);
    gl.bindTexture(GL_TEXTURE_2D, m_depthTex);
  }

  {
    auto shader = gl::ActiveShader{
      gl, renderContext.shaderManager(), gl::Shaders::LitCompositeShader};
    shader.set("ColorTex", 0);
    shader.set("DepthTex", 1);
    shader.set("DepthA", reproject.depthA);
    shader.set("DepthB", reproject.depthB);
    shader.set("HasDepth", hasDepth);
    shader.set("FlipV", frame.topDown);

    static constexpr GLfloat kQuadPos[8] = {
      -1.0f, -1.0f,
       1.0f, -1.0f,
       1.0f,  1.0f,
      -1.0f,  1.0f,
    };
    static constexpr GLfloat kQuadUv[8] = {
      0.0f, 0.0f,
      1.0f, 0.0f,
      1.0f, 1.0f,
      0.0f, 1.0f,
    };

    gl.bindBuffer(GL_ARRAY_BUFFER, 0);
    gl.bindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    gl.clientActiveTexture(GL_TEXTURE0);
    gl.enableClientState(GL_VERTEX_ARRAY);
    gl.enableClientState(GL_TEXTURE_COORD_ARRAY);
    gl.vertexPointer(2, GL_FLOAT, 0, kQuadPos);
    gl.texCoordPointer(2, GL_FLOAT, 0, kQuadUv);
    gl.drawArrays(GL_TRIANGLE_FAN, 0, 4);
    gl.disableClientState(GL_TEXTURE_COORD_ARRAY);
    gl.disableClientState(GL_VERTEX_ARRAY);
  }

  // Restore clean OpenGL state for TrenchBroom's overlay pass
  gl.activeTexture(GL_TEXTURE1);
  gl.bindTexture(GL_TEXTURE_2D, 0);
  gl.activeTexture(GL_TEXTURE0);
  gl.bindTexture(GL_TEXTURE_2D, 0);
  gl.depthFunc(GL_LEQUAL);
  gl.enable(GL_CULL_FACE);
  gl.enable(GL_BLEND);

  return true;
}

void LitViewportOverlay::releaseGlResources(gl::Gl& gl)
{
  if (m_colorTex != 0)
  {
    gl.deleteTextures(1, &m_colorTex);
    m_colorTex = 0;
  }
  if (m_depthTex != 0)
  {
    gl.deleteTextures(1, &m_depthTex);
    m_depthTex = 0;
  }
  m_texWidth = 0;
  m_texHeight = 0;
  m_lastUploadedSeq = 0;
  m_depthAllocated = false;
}

} // namespace tb::ui

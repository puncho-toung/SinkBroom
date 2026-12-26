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

#pragma once

#include "gl/MiniGl.h"

#include <cstdint>

namespace tb
{
namespace gl
{
class Gl;
}

namespace lit
{
struct LitFrameView;
}

namespace render
{
class RenderContext;
}

namespace ui
{

/**
 * OpenGL 2.1 fullscreen backdrop compositor for MapView3D.
 * Uploads Sink's sRGB RGBA8 color + reversed-Z R32F depth frames and blits them into
 * the active OpenGL framebuffer with exact depth reprojection so TrenchBroom's 3D grid,
 * selection wireframes, gizmos, entity links, and light volumes depth-test cleanly.
 */
class LitViewportOverlay
{
public:
  LitViewportOverlay() = default;
  ~LitViewportOverlay() = default;

  LitViewportOverlay(const LitViewportOverlay&) = delete;
  LitViewportOverlay& operator=(const LitViewportOverlay&) = delete;

  bool draw(render::RenderContext& renderContext, const lit::LitFrameView& frame);
  void releaseGlResources(gl::Gl& gl);

private:
  void ensureTextures(
    gl::Gl& gl, std::uint32_t width, std::uint32_t height, bool hasDepth);

  GLuint m_colorTex = 0;
  GLuint m_depthTex = 0;
  std::uint32_t m_texWidth = 0;
  std::uint32_t m_texHeight = 0;
  std::uint64_t m_lastUploadedSeq = 0;
  bool m_depthAllocated = false;
  bool m_useLuminanceDepthFallback = false;
};

} // namespace ui
} // namespace tb

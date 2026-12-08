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

#pragma once

#include "gl/MiniGl.h"

#include <cstdint>
#include <limits>
#include <vector>

namespace tb::gl
{
class Gl;
class VboManager;
} // namespace tb::gl

namespace tb::render
{

/**
 * OpenGL 2.1 compatible 2D RGBA8 lookup table holding per-brush render state
 * (selection/lock/hide/highlight class, face-render flag, encoded edge fade scale).
 *
 * Updates mark only modified rows dirty and upload them incrementally via
 * glTexSubImage2D, so toggling 1..N brushes never rebuilds or re-uploads vertex geometry.
 */
class BrushStateTexture
{
public:
  static constexpr GLsizei TextureWidth = 2048;

  static constexpr uint8_t StateHidden = 0;
  static constexpr uint8_t StateDefault = 64;
  static constexpr uint8_t StateLocked = 128;
  static constexpr uint8_t StateSelected = 192;
  static constexpr uint8_t StateHighlighted = 255;

  struct Texel
  {
    uint8_t stateClass = StateHidden;
    uint8_t flags = 0;
    uint8_t edgeScale = 0;
    uint8_t alpha = 255;

    bool operator==(const Texel&) const = default;
  };
  static_assert(sizeof(Texel) == 4);

private:
  std::vector<Texel> m_texels;
  std::vector<uint32_t> m_freeSlots;
  uint32_t m_nextSlot = 0;
  uint32_t m_activeCount = 0;

  GLuint m_textureId = 0;
  GLsizei m_allocatedHeight = 0;
  gl::VboManager* m_vboManager = nullptr;

  int m_dirtyMinRow = std::numeric_limits<int>::max();
  int m_dirtyMaxRow = -1;
  bool m_needsFullUpload = false;

public:
  BrushStateTexture() = default;
  ~BrushStateTexture();

  BrushStateTexture(const BrushStateTexture&) = delete;
  BrushStateTexture& operator=(const BrushStateTexture&) = delete;

  uint32_t allocateSlot();
  void freeSlot(uint32_t slot);
  void setSlot(uint32_t slot, Texel texel);
  Texel slotTexel(uint32_t slot) const;

  void clear();

  bool dirty() const;
  GLsizei width() const;
  GLsizei height() const;
  uint32_t capacity() const;
  uint32_t activeSlotCount() const;
  GLuint textureId() const;

  void prepare(gl::Gl& gl, gl::VboManager& vboManager);
  void bind(gl::Gl& gl, GLenum textureUnit = GL_TEXTURE1) const;
  void unbind(gl::Gl& gl, GLenum textureUnit = GL_TEXTURE1) const;
};

} // namespace tb::render

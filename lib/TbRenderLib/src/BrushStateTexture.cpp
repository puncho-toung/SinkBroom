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

#include "render/BrushStateTexture.h"

#include "gl/GlInterface.h"
#include "gl/VboManager.h"

#include "kd/contracts.h"

#include <algorithm>
#include <utility>

namespace tb::render
{

BrushStateTexture::~BrushStateTexture()
{
  if (m_textureId != 0 && m_vboManager != nullptr)
  {
    m_vboManager->destroyTexture(std::exchange(m_textureId, 0));
  }
}

uint32_t BrushStateTexture::allocateSlot()
{
  ++m_activeCount;
  if (!m_freeSlots.empty())
  {
    const auto slot = m_freeSlots.back();
    m_freeSlots.pop_back();
    setSlot(slot, Texel{});
    return slot;
  }

  const auto slot = m_nextSlot++;
  if (slot >= m_texels.size())
  {
    const auto currentRows =
      static_cast<GLsizei>(m_texels.size() / static_cast<size_t>(TextureWidth));
    const auto requiredRows = static_cast<GLsizei>(
      (static_cast<size_t>(m_nextSlot) + static_cast<size_t>(TextureWidth) - 1u)
      / static_cast<size_t>(TextureWidth));
    const auto grownRows = std::max(requiredRows, std::max<GLsizei>(1, currentRows * 2));
    m_texels.resize(static_cast<size_t>(grownRows) * static_cast<size_t>(TextureWidth));
    m_needsFullUpload = true;
  }
  else
  {
    m_texels[slot] = Texel{};
    if (!m_needsFullUpload)
    {
      const auto row = static_cast<int>(slot / static_cast<uint32_t>(TextureWidth));
      m_dirtyMinRow = std::min(m_dirtyMinRow, row);
      m_dirtyMaxRow = std::max(m_dirtyMaxRow, row);
    }
  }
  return slot;
}

void BrushStateTexture::freeSlot(const uint32_t slot)
{
  contract_pre(slot < m_texels.size());
  contract_pre(m_activeCount > 0);
  --m_activeCount;
  setSlot(slot, Texel{});
  m_freeSlots.push_back(slot);
}

void BrushStateTexture::setSlot(const uint32_t slot, const Texel texel)
{
  contract_pre(slot < m_texels.size());
  if (m_texels[slot] == texel)
  {
    return;
  }
  m_texels[slot] = texel;
  if (!m_needsFullUpload)
  {
    const auto row = static_cast<int>(slot / static_cast<uint32_t>(TextureWidth));
    m_dirtyMinRow = std::min(m_dirtyMinRow, row);
    m_dirtyMaxRow = std::max(m_dirtyMaxRow, row);
  }
}

BrushStateTexture::Texel BrushStateTexture::slotTexel(const uint32_t slot) const
{
  contract_pre(slot < m_texels.size());
  return m_texels[slot];
}

void BrushStateTexture::clear()
{
  if (m_textureId != 0 && m_vboManager != nullptr)
  {
    m_vboManager->destroyTexture(std::exchange(m_textureId, 0));
  }
  m_texels.clear();
  m_freeSlots.clear();
  m_nextSlot = 0;
  m_activeCount = 0;
  m_allocatedHeight = 0;
  m_dirtyMinRow = std::numeric_limits<int>::max();
  m_dirtyMaxRow = -1;
  m_needsFullUpload = false;
}

bool BrushStateTexture::dirty() const
{
  return m_needsFullUpload || (m_dirtyMaxRow >= m_dirtyMinRow);
}

GLsizei BrushStateTexture::width() const
{
  return TextureWidth;
}

GLsizei BrushStateTexture::height() const
{
  if (m_allocatedHeight > 0)
  {
    return m_allocatedHeight;
  }
  return std::max<GLsizei>(
    1, static_cast<GLsizei>(m_texels.size() / static_cast<size_t>(TextureWidth)));
}

uint32_t BrushStateTexture::capacity() const
{
  return static_cast<uint32_t>(m_texels.size());
}

uint32_t BrushStateTexture::activeSlotCount() const
{
  return m_activeCount;
}

GLuint BrushStateTexture::textureId() const
{
  return m_textureId;
}

void BrushStateTexture::prepare(gl::Gl& gl, gl::VboManager& vboManager)
{
  if (m_vboManager)
  {
    contract_assert(m_vboManager == &vboManager);
  }
  else
  {
    m_vboManager = &vboManager;
  }

  if (m_texels.empty())
  {
    m_texels.resize(static_cast<size_t>(TextureWidth));
    m_needsFullUpload = true;
  }

  const auto targetHeight =
    static_cast<GLsizei>(m_texels.size() / static_cast<size_t>(TextureWidth));

  if (m_textureId == 0)
  {
    gl.genTextures(1, &m_textureId);
    m_needsFullUpload = true;
  }

  if (targetHeight != m_allocatedHeight)
  {
    m_needsFullUpload = true;
  }

  if (!dirty())
  {
    return;
  }

  gl.activeTexture(GL_TEXTURE0);
  gl.bindTexture(GL_TEXTURE_2D, m_textureId);
  gl.pixelStorei(GL_UNPACK_SWAP_BYTES, 0);
  gl.pixelStorei(GL_UNPACK_LSB_FIRST, 0);
  gl.pixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  gl.pixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
  gl.pixelStorei(GL_UNPACK_SKIP_ROWS, 0);
  gl.pixelStorei(GL_UNPACK_ALIGNMENT, 1);

  if (m_needsFullUpload)
  {
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.texImage2D(
      GL_TEXTURE_2D,
      0,
      GL_RGBA,
      TextureWidth,
      targetHeight,
      0,
      GL_RGBA,
      GL_UNSIGNED_BYTE,
      m_texels.data());
    m_allocatedHeight = targetHeight;
    m_needsFullUpload = false;
  }
  else if (m_dirtyMaxRow >= m_dirtyMinRow)
  {
    const auto rowCount = m_dirtyMaxRow - m_dirtyMinRow + 1;
    const auto* rowData =
      m_texels.data() + static_cast<size_t>(m_dirtyMinRow) * static_cast<size_t>(TextureWidth);
    gl.texSubImage2D(
      GL_TEXTURE_2D,
      0,
      0,
      m_dirtyMinRow,
      TextureWidth,
      rowCount,
      GL_RGBA,
      GL_UNSIGNED_BYTE,
      rowData);
  }

  gl.bindTexture(GL_TEXTURE_2D, 0);
  m_dirtyMinRow = std::numeric_limits<int>::max();
  m_dirtyMaxRow = -1;
}

void BrushStateTexture::bind(gl::Gl& gl, const GLenum textureUnit) const
{
  contract_pre(m_textureId != 0);
  gl.activeTexture(textureUnit);
  gl.bindTexture(GL_TEXTURE_2D, m_textureId);
  gl.activeTexture(GL_TEXTURE0);
}

void BrushStateTexture::unbind(gl::Gl& gl, const GLenum textureUnit) const
{
  gl.activeTexture(textureUnit);
  gl.bindTexture(GL_TEXTURE_2D, 0);
  gl.activeTexture(GL_TEXTURE0);
}

} // namespace tb::render

/*
 Copyright (C) 2010 Kristian Duske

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

#include "render/TextAnchor.h"

#include "gl/Camera.h"

#include "vm/vec.h"

#include <algorithm>
#include <cmath>

namespace tb::render
{

TextAnchor::~TextAnchor() = default;

TextAnchor3D::~TextAnchor3D() = default;

vm::vec3f TextAnchor3D::offset(const gl::Camera& camera, const vm::vec2f& size) const
{
  const auto halfSize = size / 2.0f;
  const auto a = alignment();
  const auto factors = alignmentFactors(a);
  const auto extra = extraOffsets(a);

  return camera.project(basePosition())
         + vm::vec3f{
           vm::round(factors.xy() * size.xy() - halfSize.xy() + extra.xy()),
           0.0f,
         };
}

vm::vec3f TextAnchor3D::position(const gl::Camera& /* camera */) const
{
  return basePosition();
}

vm::vec2f TextAnchor3D::alignmentFactors(const TextAlignment::Type a) const
{
  vm::vec2f factors;
  if ((a & TextAlignment::Left))
  {
    factors[0] = +0.5f;
  }
  else if ((a & TextAlignment::Right))
  {
    factors[0] = -0.5f;
  }
  if ((a & TextAlignment::Top))
  {
    factors[1] = -0.5f;
  }
  else if ((a & TextAlignment::Bottom))
  {
    factors[1] = +0.5f;
  }
  return factors;
}

vm::vec2f TextAnchor3D::extraOffsets(const TextAlignment::Type /* a */) const
{
  return vm::vec2f{0, 0};
}

vm::vec3f SimpleTextAnchor::basePosition() const
{
  return m_position;
}

TextAlignment::Type SimpleTextAnchor::alignment() const
{
  return m_alignment;
}

vm::vec2f SimpleTextAnchor::extraOffsets(const TextAlignment::Type /* a */) const
{
  return m_extraOffsets;
}

SimpleTextAnchor::SimpleTextAnchor(
  const vm::vec3f& position,
  const TextAlignment::Type alignment,
  const vm::vec2f& extraOffsets)
  : m_position{position}
  , m_alignment{alignment}
  , m_extraOffsets{extraOffsets}
{
}

ScreenTextAnchor::ScreenTextAnchor(
  const vm::vec2f& cursorTopLeft,
  const vm::vec2f& cursorOffset,
  const float viewportMargin)
  : m_cursorTopLeft{cursorTopLeft}
  , m_cursorOffset{cursorOffset}
  , m_viewportMargin{viewportMargin}
{
}

vm::vec3f ScreenTextAnchor::offset(
  const gl::Camera& camera, const vm::vec2f& size) const
{
  const auto& viewport = camera.viewport();
  const auto vpW = static_cast<float>(viewport.width);
  const auto vpH = static_cast<float>(viewport.height);

  // Convert top-left logical cursor coordinates to TextRenderer bottom-left coordinates.
  const auto cx = m_cursorTopLeft.x();
  const auto cy = vpH - m_cursorTopLeft.y();

  auto x = cx + m_cursorOffset.x();
  auto y = m_cursorOffset.y() <= 0.0f ? (cy + m_cursorOffset.y() - size.y())
                                      : (cy + m_cursorOffset.y());

  if (x + size.x() + m_viewportMargin > vpW)
  {
    x = cx - std::abs(m_cursorOffset.x()) - size.x();
  }
  if (y < m_viewportMargin)
  {
    y = cy + std::abs(m_cursorOffset.y());
  }
  else if (y + size.y() + m_viewportMargin > vpH)
  {
    y = cy - std::abs(m_cursorOffset.y()) - size.y();
  }

  const auto maxX = vpW - size.x() - m_viewportMargin;
  x = maxX >= m_viewportMargin ? std::clamp(x, m_viewportMargin, maxX) : m_viewportMargin;

  const auto maxY = vpH - size.y() - m_viewportMargin;
  y = maxY >= m_viewportMargin ? std::clamp(y, m_viewportMargin, maxY) : m_viewportMargin;

  return vm::vec3f{std::round(x), std::round(y), 0.0f};
}

vm::vec3f ScreenTextAnchor::position(const gl::Camera& camera) const
{
  return camera.position() + camera.direction() * std::max(1.0f, camera.nearPlane());
}

} // namespace tb::render

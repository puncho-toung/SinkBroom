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

#include "gl/OrthographicCamera.h"
#include "gl/PerspectiveCamera.h"
#include "render/TextAnchor.h"

#include "vm/vec.h"

#include <catch2/catch_test_macros.hpp>

namespace tb::render
{

TEST_CASE("SimpleTextAnchor")
{
  auto camera = gl::OrthographicCamera{};
  const auto position = vm::vec3f{10, 20, 30};
  const auto size = vm::vec2f{40, 16};
  const auto base = camera.project(position);

  SECTION("position")
  {
    const auto anchor = SimpleTextAnchor{position, TextAlignment::Center};
    CHECK(anchor.position(camera) == position);
  }

  SECTION("offset")
  {
    SECTION("Center alignment (no horizontal or vertical bit set) centers the text")
    {
      const auto anchor = SimpleTextAnchor{position, TextAlignment::Center};
      const auto expected = base + vm::vec3f{vm::round(-size / 2.0f), 0.0f};
      CHECK(anchor.offset(camera, size) == expected);
    }

    SECTION("Left | Top anchors the text's left and top edges to the position")
    {
      const auto anchor =
        SimpleTextAnchor{position, TextAlignment::Left | TextAlignment::Top};
      const auto expected = base + vm::vec3f{0.0f, -size.y(), 0.0f};
      CHECK(anchor.offset(camera, size) == expected);
    }

    SECTION("Right | Bottom anchors the text's right and bottom edges to the position")
    {
      const auto anchor =
        SimpleTextAnchor{position, TextAlignment::Right | TextAlignment::Bottom};
      const auto expected = base + vm::vec3f{-size.x(), 0.0f, 0.0f};
      CHECK(anchor.offset(camera, size) == expected);
    }

    SECTION(
      "an axis with neither of its two bits set is centered on that axis, just like "
      "Center, even when the other axis is aligned")
    {
      const auto anchor = SimpleTextAnchor{position, TextAlignment::Left};
      const auto expected = base + vm::vec3f{0.0f, vm::round(-size.y() / 2.0f), 0.0f};
      CHECK(anchor.offset(camera, size) == expected);
    }

    SECTION("applies extraOffsets on top of the alignment")
    {
      const auto extra = vm::vec2f{3, -7};
      const auto anchor = SimpleTextAnchor{position, TextAlignment::Center, extra};
      const auto expected = base + vm::vec3f{vm::round(-size / 2.0f + extra), 0.0f};
      CHECK(anchor.offset(camera, size) == expected);
    }
  }
}

TEST_CASE("ScreenTextAnchor")
{
  auto orthoCam = gl::OrthographicCamera{};
  orthoCam.setViewport(gl::Camera::Viewport{0, 0, 800, 600});

  auto perspCam = gl::PerspectiveCamera{};
  perspCam.setViewport(gl::Camera::Viewport{0, 0, 800, 600});

  const auto size = vm::vec2f{100.0f, 32.0f};

  SECTION("position stays strictly in front of both orthographic and perspective cameras")
  {
    const auto anchor = ScreenTextAnchor{vm::vec2f{200.0f, 150.0f}};
    CHECK(orthoCam.perpendicularDistanceTo(anchor.position(orthoCam)) > 0.0f);
    CHECK(perspCam.perpendicularDistanceTo(anchor.position(perspCam)) > 0.0f);
  }

  SECTION("offset places box below-right of cursor in bottom-left viewport coordinates")
  {
    const auto anchor = ScreenTextAnchor{vm::vec2f{200.0f, 150.0f}};
    // cy = 600 - 150 = 450; x = 200 + 16 = 216; y = 450 - 12 - 32 = 406
    CHECK(anchor.offset(orthoCam, size) == vm::vec3f{216.0f, 406.0f, 0.0f});
  }

  SECTION("offset flips left and up when near bottom-right corner and stays inside margin")
  {
    const auto anchor = ScreenTextAnchor{vm::vec2f{760.0f, 580.0f}};
    const auto off = anchor.offset(orthoCam, size);
    // Flips left: 760 - 16 - 100 = 644; flips up: (600 - 580) + 12 = 32
    CHECK(off == vm::vec3f{644.0f, 32.0f, 0.0f});
    CHECK(off.x() >= 8.0f);
    CHECK(off.x() + size.x() <= 800.0f - 8.0f);
    CHECK(off.y() >= 8.0f);
    CHECK(off.y() + size.y() <= 600.0f - 8.0f);
  }

  SECTION("offset clamps when cursor is outside viewport bounds")
  {
    const auto anchor = ScreenTextAnchor{vm::vec2f{-50.0f, -50.0f}};
    const auto off = anchor.offset(orthoCam, size);
    CHECK(off.x() == 8.0f);
    CHECK(off.y() == 600.0f - size.y() - 8.0f);
  }
}

} // namespace tb::render

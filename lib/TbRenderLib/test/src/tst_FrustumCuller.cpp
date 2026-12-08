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
#include "render/FrustumCuller.h"

#include "vm/bbox.h"
#include "vm/mat.h"
#include "vm/mat_ext.h"
#include "vm/vec.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace tb::render
{

TEST_CASE("FrustumCuller")
{
  SECTION("perspective camera frustum inclusion and exclusion")
  {
    const auto camera = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      262144.0f,
      gl::Camera::Viewport{0, 0, 1000, 1000},
      vm::vec3f{0.0f, 0.0f, 0.0f},
      vm::vec3f{1.0f, 0.0f, 0.0f},
      vm::vec3f{0.0f, 0.0f, 1.0f}};
    const auto culler = FrustumCuller::fromCamera(camera);

    // Directly in front of camera
    CHECK(culler.intersects(vm::bbox3f{{100.0f, -32.0f, -32.0f}, {200.0f, 32.0f, 32.0f}}));
    // Far away at 200,000 units (covered by D4 262,144 far plane)
    CHECK(
      culler.intersects(vm::bbox3f{{200000.0f, -32.0f, -32.0f}, {200100.0f, 32.0f, 32.0f}}));

    // Behind camera / before near plane
    CHECK(
      !culler.intersects(vm::bbox3f{{-200.0f, -32.0f, -32.0f}, {-10.0f, 32.0f, 32.0f}}));
    // Beyond far plane
    CHECK(
      !culler.intersects(vm::bbox3f{{270000.0f, -32.0f, -32.0f}, {270100.0f, 32.0f, 32.0f}}));
    // Completely to the left / right / top / bottom
    CHECK(
      !culler.intersects(vm::bbox3f{{100.0f, 500.0f, -10.0f}, {200.0f, 600.0f, 10.0f}}));
    CHECK(
      !culler.intersects(vm::bbox3f{{100.0f, -600.0f, -10.0f}, {200.0f, -500.0f, 10.0f}}));
    CHECK(
      !culler.intersects(vm::bbox3f{{100.0f, -10.0f, 500.0f}, {200.0f, 10.0f, 600.0f}}));
    CHECK(
      !culler.intersects(vm::bbox3f{{100.0f, -10.0f, -600.0f}, {200.0f, 10.0f, -500.0f}}));

    // Clip frustum uses perspective_matrix() directly (vFrustum = tan(fov/2) * 0.75 * near),
    // so at x = 1000 with 90 deg FOV, frustum reaches |y| = 750.
    CHECK(
      culler.intersects(vm::bbox3f{{990.0f, 680.0f, -10.0f}, {1010.0f, 720.0f, 10.0f}}));
    CHECK(
      !culler.intersects(vm::bbox3f{{990.0f, 880.0f, -10.0f}, {1010.0f, 920.0f, 10.0f}}));
  }

  SECTION("orthographic camera frustum inclusion and exclusion")
  {
    auto camera = gl::OrthographicCamera{
      1.0f,
      10000.0f,
      gl::Camera::Viewport{0, 0, 800, 600},
      vm::vec3f{0.0f, 0.0f, 5000.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};
    camera.setZoom(1.0f);
    const auto culler = FrustumCuller::fromCamera(camera);

    CHECK(culler.intersects(vm::bbox3f{{-100.0f, -100.0f, 0.0f}, {100.0f, 100.0f, 64.0f}}));
    CHECK(
      !culler.intersects(vm::bbox3f{{1000.0f, -100.0f, 0.0f}, {1200.0f, 100.0f, 64.0f}}));
    CHECK(
      !culler.intersects(vm::bbox3f{{-100.0f, 1000.0f, 0.0f}, {100.0f, 1200.0f, 64.0f}}));

    // Zooming out to 0.005 (D4) brings the distant box into view
    camera.setZoom(0.005f);
    const auto zoomedOutCuller = FrustumCuller::fromCamera(camera);
    CHECK(zoomedOutCuller.intersects(
      vm::bbox3f{{10000.0f, -100.0f, 0.0f}, {10200.0f, 100.0f, 64.0f}}));
  }

  SECTION("transformBounds and minPerpDistanceToBounds")
  {
    const auto box = vm::bbox3f{{-10.0f, -20.0f, -30.0f}, {10.0f, 20.0f, 30.0f}};
    const auto xform = vm::translation_matrix(vm::vec3f{100.0f, 200.0f, 300.0f});
    const auto moved = FrustumCuller::transformBounds(box, xform);
    CHECK(moved.min == vm::vec3f{90.0f, 180.0f, 270.0f});
    CHECK(moved.max == vm::vec3f{110.0f, 220.0f, 330.0f});

    const auto dist = FrustumCuller::minPerpDistanceToBounds(
      vm::bbox3f{{500.0f, -10.0f, -10.0f}, {600.0f, 10.0f, 10.0f}},
      vm::vec3f{0.0f, 0.0f, 0.0f},
      vm::vec3f{1.0f, 0.0f, 0.0f});
    CHECK(dist == Catch::Approx(500.0f));
  }
}

} // namespace tb::render

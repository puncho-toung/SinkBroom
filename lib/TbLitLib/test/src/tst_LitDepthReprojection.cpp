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

#include "lit/LitDepthReprojection.h"

#include <cmath>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace tb::lit
{

TEST_CASE("computeSinkFov matches 4:3 reference horizontal FOV")
{
  SECTION("4:3 viewport keeps horizontal FOV equal to TB zoomed FOV")
  {
    const auto fov = computeSinkFov(90.0f, 800u, 600u);
    CHECK(fov.fovXDeg == Catch::Approx(90.0f).margin(1e-3f));
    // 2 * atan(0.75 * tan(45 deg)) = 2 * atan(0.75) = 73.739795 deg
    CHECK(fov.fovYDeg == Catch::Approx(73.7398f).margin(1e-2f));
  }

  SECTION("16:9 viewport widens horizontal FOV while keeping vertical FOV constant")
  {
    const auto fov43 = computeSinkFov(90.0f, 800u, 600u);
    const auto fov169 = computeSinkFov(90.0f, 1920u, 1080u);
    CHECK(fov169.fovYDeg == Catch::Approx(fov43.fovYDeg).margin(1e-3f));
    // 2 * atan(0.75 * 16/9) = 2 * atan(4/3) = 106.2602 deg
    CHECK(fov169.fovXDeg == Catch::Approx(106.2602f).margin(1e-2f));
  }
}

TEST_CASE("computeDepthReprojectParams maps Sink reversed-Z into OpenGL [0, 1]")
{
  const float tbNear = 1.0f;
  const float tbFar = 8000.0f;
  const float sinkZNear = 1.0f;
  const auto params = computeDepthReprojectParams(tbNear, tbFar, sinkZNear);

  SECTION("infinity (dSink = 0) maps to 1.0")
  {
    CHECK(reprojectReversedZToGlDepth(0.0f, params) == Catch::Approx(1.0f).margin(1e-5f));
  }

  SECTION("near plane (dEye = tbNear -> dSink = sinkZNear/tbNear) maps to 0.0")
  {
    const float dSink = sinkZNear / tbNear;
    CHECK(reprojectReversedZToGlDepth(dSink, params) == Catch::Approx(0.0f).margin(1e-5f));
  }

  SECTION("far plane (dEye = tbFar) maps to 1.0")
  {
    const float dSink = sinkZNear / tbFar;
    CHECK(reprojectReversedZToGlDepth(dSink, params) == Catch::Approx(1.0f).margin(1e-5f));
  }

  SECTION("intermediate eye distance matches standard OpenGL perspective depth")
  {
    const float dEye = 248.0f;
    const float dSink = sinkZNear / dEye;
    const float expectedGl =
      (tbFar / (tbFar - tbNear)) - ((tbFar * tbNear) / (tbFar - tbNear)) / dEye;
    CHECK(
      reprojectReversedZToGlDepth(dSink, params)
      == Catch::Approx(expectedGl).margin(1e-5f));
  }

  SECTION("different sinkZNear (3.0) still matches exact eye depth")
  {
    const auto p3 = computeDepthReprojectParams(1.0f, 8000.0f, 3.0f);
    const float dEye = 500.0f;
    const float dSink = 3.0f / dEye;
    const float expectedGl =
      (8000.0f / 7999.0f) - ((8000.0f * 1.0f) / 7999.0f) / dEye;
    CHECK(reprojectReversedZToGlDepth(dSink, p3) == Catch::Approx(expectedGl).margin(1e-5f));
  }
}

} // namespace tb::lit

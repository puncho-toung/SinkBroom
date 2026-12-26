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

#include <cstdint>

namespace tb::lit
{

struct SinkFov
{
  float fovXDeg = 90.0f;
  float fovYDeg = 60.0f;
};

struct DepthReprojectParams
{
  float depthA = 1.0f;
  float depthB = 0.0f;
};

/**
 * Converts TrenchBroom's 4:3-reference horizontal zoomed FOV into Sink's exact
 * (fov_x, fov_y) pair in degrees for a physical viewport of (viewportWidthPx, viewportHeightPx).
 */
SinkFov computeSinkFov(
  float tbZoomedFovDeg, std::uint32_t viewportWidthPx, std::uint32_t viewportHeightPx);

/**
 * Computes single-FMA parameters mapping Sink reversed-Z infinite-far depth
 *   d_sink = sinkEffectiveZNear / d_eye   (0.0 at infinity)
 * into TrenchBroom's standard OpenGL [0, 1] depth buffer for perspective [tbNear, tbFar]:
 *   d_gl = clamp(depthA - depthB * d_sink, 0.0, 1.0)
 */
DepthReprojectParams computeDepthReprojectParams(
  float tbNear, float tbFar, float sinkEffectiveZNear);

float reprojectReversedZToGlDepth(float dSink, const DepthReprojectParams& params);

} // namespace tb::lit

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

#include <algorithm>
#include <cmath>

namespace tb::lit
{
namespace
{

constexpr double Pi = 3.14159265358979323846;
constexpr double Deg2Rad = Pi / 180.0;
constexpr double Rad2Deg = 180.0 / Pi;

} // namespace

SinkFov computeSinkFov(
  const float tbZoomedFovDeg,
  const std::uint32_t viewportWidthPx,
  const std::uint32_t viewportHeightPx)
{
  const double clampedTbFov = std::clamp(static_cast<double>(tbZoomedFovDeg), 1.0, 179.0);
  const double tanHalfX43 = std::tan(clampedTbFov * 0.5 * Deg2Rad);
  const double tanHalfY = 0.75 * tanHalfX43;
  const double fovYRad = 2.0 * std::atan(tanHalfY);

  const double w = static_cast<double>(std::max<std::uint32_t>(1u, viewportWidthPx));
  const double h = static_cast<double>(std::max<std::uint32_t>(1u, viewportHeightPx));
  const double aspect = w / h;
  const double fovXRad = 2.0 * std::atan(tanHalfY * aspect);

  SinkFov out;
  out.fovXDeg = static_cast<float>(std::clamp(fovXRad * Rad2Deg, 1.0, 179.0));
  out.fovYDeg = static_cast<float>(std::clamp(fovYRad * Rad2Deg, 1.0, 179.0));
  return out;
}

DepthReprojectParams computeDepthReprojectParams(
  const float tbNear, const float tbFar, const float sinkEffectiveZNear)
{
  const double n = std::max(1e-4, static_cast<double>(tbNear));
  const double f = std::max(n + 1e-2, static_cast<double>(tbFar));
  const double zNearSink = std::max(1e-5, static_cast<double>(sinkEffectiveZNear));

  const double denom = f - n;
  DepthReprojectParams p;
  p.depthA = static_cast<float>(f / denom);
  p.depthB = static_cast<float>((f * n) / (denom * zNearSink));
  return p;
}

float reprojectReversedZToGlDepth(const float dSink, const DepthReprojectParams& params)
{
  return std::clamp(params.depthA - params.depthB * dSink, 0.0f, 1.0f);
}

} // namespace tb::lit

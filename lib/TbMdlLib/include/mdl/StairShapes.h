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

#include "vm/bbox.h"
#include "vm/vec.h"

#include <cstddef>
#include <vector>

namespace tb::mdl
{

/**
 * A direction in the floor plane: for the square and alien stairs the direction in
 * which the flight rises, for the spiral stairs the side of the middle on which the
 * lowest step starts.
 */
enum class StairPlanDirection
{
  PosX,
  NegX,
  PosY,
  NegY,
};

/** How each stair flight is decomposed vertically into brushes. */
enum class StairBuildMode
{
  HorizontalLayers,
  VerticalColumns,
  Floating,
};

/** The shape of a spiral stair step seen from above. */
enum class SpiralStepShape
{
  /** Pie slices from the middle out to the sides of the box, corners included. */
  BoxWedges,
  /** Pie slices that end on the ellipse that fits inside the box. */
  CircleWedges,
  /** Rectangular blocks from the middle outward, turned by one step each. */
  RotatedBlocks,
};

/** No generated brush has an edge shorter than this or is thinner than this. */
inline constexpr double StairMinFeature = 0.5;

struct StairShapeResult
{
  std::vector<std::vector<vm::vec3d>> brushes; // one point list per convex brush
  std::vector<size_t> stepOfBrush;             // step index of each brush, 0 = lowest
  size_t stepCount = 0;                        // number of steps of the flight
  size_t dropped = 0; // pieces left out because they would be degenerate
};

struct SquareStairParams
{
  double stepHeight = 16.0;
  StairPlanDirection direction = StairPlanDirection::PosX;
  StairBuildMode buildMode = StairBuildMode::HorizontalLayers;
  double thickness = 8.0; // height of each floating slab
  bool enclosed = false;
};

struct FloatingStairParams
{
  double stepHeight = 16.0;
  StairPlanDirection direction = StairPlanDirection::PosX;
  double thickness = 8.0; // height of each slab
};

struct SpiralStairParams
{
  double stepHeight = 16.0;
  StairPlanDirection direction = StairPlanDirection::PosX; // side of the first step
  double turnDegrees = 360.0;
  bool clockwise = false; // seen from above
  SpiralStepShape shape = SpiralStepShape::BoxWedges;
  double innerRadius = 0.0;
  StairBuildMode buildMode = StairBuildMode::VerticalColumns;
  double thickness = 8.0; // height of each floating slab
  bool enclosed = false;
};

struct AlienStairParams
{
  double stepHeight = 16.0;
  StairPlanDirection direction = StairPlanDirection::PosX;
  double depthPercent = 25.0; // depth of the C as a percentage of the box length
  size_t segments = 4;        // straight pieces of the C
  bool tipsTowardPositive = true; // the C's tips point toward + along the stair axis
  StairBuildMode buildMode = StairBuildMode::VerticalColumns;
  double thickness = 8.0; // height of each floating slab
  bool enclosed = false;
};

/** The number of steps for the given box and step height, as the existing styles. */
size_t stairStepCount(const vm::bbox3d& bounds, double stepHeight);

/** The top of step i (0 = lowest), as the existing styles. */
double stairStepTop(const vm::bbox3d& bounds, double stepHeight, size_t i);

StairShapeResult makeSquareStairs(
  const vm::bbox3d& bounds, const SquareStairParams& params);

StairShapeResult makeFloatingStairs(
  const vm::bbox3d& bounds, const FloatingStairParams& params);

StairShapeResult makeSpiralStairs(
  const vm::bbox3d& bounds, const SpiralStairParams& params);

StairShapeResult makeAlienStairs(const vm::bbox3d& bounds, const AlienStairParams& params);

} // namespace tb::mdl

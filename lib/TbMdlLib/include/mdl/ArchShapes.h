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

#include "base/Result.h"
#include "mdl/CircleShape.h"

#include "vm/bbox.h"
#include "vm/util.h"
#include "vm/vec.h"

#include <cstddef>
#include <string>
#include <vector>

namespace tb::mdl
{
class Brush;
class BrushBuilder;

/** The architectural style the arch shape tool builds. Round is the plain arch. */
enum class ArchStyle
{
  Round,
  Arabic,
  Gothic,
  Oriental,
};

/** The arch profiles, grouped by style in the order the editor lists them. */
enum class ArchShape
{
  Round,
  // Arabic
  Horseshoe,
  PointedHorseshoe,
  Multifoil,
  // Gothic
  Pointed,
  Ogee,
  Tudor,
  Trefoil,
  // Oriental
  Onion,
  Cusped,
  MoonGate,
  FlaredLintel,
};

/**
 * The settings of the styled arch shapes. Each shape reads only its own fields; the
 * angles are in degrees, the shares in percent and the lengths in units.
 */
struct ArchProfile
{
  ArchShape shape = ArchShape::Round;

  double closing = 30.0;       // Horseshoe, Pointed horseshoe: degrees below the widest
  double sharpness = 1.0;      // Pointed, Pointed horseshoe: arc radius / span
  size_t lobes = 5;            // Multifoil
  double ogeeBulge = 60.0;     // Ogee: degrees the lower curve turns
  double tipHeight = 50.0;     // Ogee, Onion: share of the height in the reverse curve
  double tudorFlatness = 50.0; // Tudor: percent
  double lobeSize = 60.0;      // Trefoil: percent of a half circle
  double onionBulge = 25.0;    // Onion: degrees the swell continues below the widest
  size_t cusps = 8;            // Cusped
  double cuspDepth = 40.0;     // Cusped: percent of a half circle
  double sillHeight = 16.0;    // Moon gate: units
  double beamDepth = 16.0;     // Flared lintel: units
  double flareHeight = 16.0;   // Flared lintel: units
  double flareLength = 64.0;   // Flared lintel: units

  bool operator==(const ArchProfile&) const = default;
};

ArchStyle archStyle(ArchShape shape);

/** The shapes of the given style in the order the editor lists them. */
const std::vector<ArchShape>& archShapes(ArchStyle style);

/** Whether the band thickness applies to the given shape. */
bool archShapeUsesThickness(ArchShape shape);

/** Whether the spandrel (the fill between the arch and its bounds) applies. */
bool archShapeUsesSpandrel(ArchShape shape);

/** The number of curve segments per full turn that the given circle shape asks for. */
size_t archSegmentsPerTurn(const CircleShape& circleShape);

/** Convex pieces of a styled arch in its cross-section, each counter-clockwise. */
struct ArchShapePieces
{
  std::vector<std::vector<vm::vec2d>> arch;
  std::vector<std::vector<vm::vec2d>> spandrel;
  // Pieces left out because they would have been thinner or shorter than half a unit.
  size_t dropped = 0;
};

/**
 * Builds the cross-section of a styled arch that fills the given box. The box's x is the
 * span and its y the vertical direction; the arch springs from the bottom of the box.
 * Every piece is convex, no two overlap and none has an edge shorter than half a unit.
 * The Round shape is not built here (see BrushBuilder::createArch); it yields nothing.
 */
ArchShapePieces makeArchShapePieces(
  const vm::bbox2d& box,
  double thickness,
  size_t segmentsPerTurn,
  bool spandrel,
  const ArchProfile& profile);

/**
 * The cross-section pieces extruded through the bounds along the tunnel axis, laid out
 * on the same axes as BrushBuilder::createArch. One point list per convex brush.
 */
std::vector<std::vector<vm::vec3d>> makeArchShapeBrushPoints(
  const vm::bbox3d& bounds,
  double thickness,
  const CircleShape& circleShape,
  vm::axis::type axis,
  bool spandrel,
  const ArchProfile& profile,
  size_t* dropped = nullptr);

/**
 * Creates the brushes of a styled arch. A piece whose brush cannot be built is left out
 * rather than failing the whole shape.
 */
Result<std::vector<Brush>> createArchShapeBrushes(
  const BrushBuilder& builder,
  const vm::bbox3d& bounds,
  double thickness,
  const CircleShape& circleShape,
  vm::axis::type axis,
  bool spandrel,
  const ArchProfile& profile,
  const std::string& materialName,
  size_t* dropped = nullptr);

} // namespace tb::mdl

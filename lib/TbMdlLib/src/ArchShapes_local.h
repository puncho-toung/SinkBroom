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

#include "mdl/ArchShapes.h"

#include "vm/bbox.h"
#include "vm/constants.h"
#include "vm/vec.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace tb::mdl::arch_detail
{

/*
 * How the styled arches are built
 *
 * Standard arches are bands between an inner and outer curve that are star-shaped about
 * a centre point C: each ray from C meets each curve once. The band is cut along rays
 * from C through every vertex of both curves so every piece is convex and pairwise
 * disjoint. When a proud keystone is enabled, the upper sector is split into three
 * disjoint angular sectors (left wing, independent central keystone brush, right wing),
 * with spandrels split cleanly around the keystone. Flat arches with no curve modifiers
 * radiate splayed voussoirs from a virtual centre below the soffit atop vertical jambs.
 * Keyhole arches compose a circular horseshoe above vertical lower jamb blocks. Moon
 * gates sit flat on the floor with aligned inner/outer angular sampling and an optional
 * raised sill curb. Flared lintels build a full Torii/Paifang post-and-lintel gateway
 * with two supporting posts sharing exact edges with the underside of the flared beam.
 */

using Chain = std::vector<vm::vec2d>;
using Polygon = std::vector<vm::vec2d>;

inline constexpr double MinEdge = 0.5;
inline constexpr double Pi = vm::Cd::pi();
inline constexpr double HalfPi = vm::Cd::half_pi();
inline constexpr double TwoPi = vm::Cd::two_pi();
inline constexpr double AngleEpsilon = 1e-9;

// A chain together with the angle of each of its points about the decomposition centre;
// the angles fall strictly from the first point to the last.
struct AngledChain
{
  Chain points;
  std::vector<double> angles;
};

// Curves (ArchShapesCurves.cpp)
double cross2(const vm::vec2d& a, const vm::vec2d& b);
double distance2(const vm::vec2d& a, const vm::vec2d& b);
double radians(double degrees);
vm::vec2d withX(const vm::vec2d& p, double x);
vm::vec2d withY(const vm::vec2d& p, double y);
double maxClosingAngle(double radius);
Chain pointedHalf(double radius, double closingAngle, size_t perTurn);
Chain fitProfile(
  const Chain& half, double cx, double vMin, double halfWidth, double height);
Chain applyRampant(
  const Chain& sym,
  double cx,
  double vMin,
  double halfWidth,
  double height,
  double leftLift,
  double rightLift);
Chain scallop(
  const Chain& base,
  const vm::vec2d& center,
  size_t lobes,
  double depthShare,
  size_t perTurn,
  bool clampEndsToCenterY = true);
Chain buildUnitHalf(const ArchProfile& profile, size_t perTurn);

// Slicer (ArchShapesSlicer.cpp)
AngledChain cleanChain(
  const AngledChain& chain, std::optional<vm::vec2d> protectedPoint = std::nullopt);
AngledChain angledArchChain(const Chain& chain, const vm::vec2d& center);
AngledChain pointChain(const vm::vec2d& point);
vm::vec2d rayHit(
  const vm::vec2d& center, double angle, const vm::vec2d& a, const vm::vec2d& b);
vm::vec2d evalChainAtAngle(
  const AngledChain& chain, const vm::vec2d& center, double angle);
AngledChain sliceAngledChain(
  const AngledChain& chain, const vm::vec2d& center, double aStart, double aEnd);
std::optional<Polygon> finalizeSinglePiece(Polygon piece, size_t& dropped);
std::vector<Polygon> finishPieces(std::vector<Polygon> pieces, size_t& dropped);
Polygon simplifyForBrush(Polygon polygon, double depth);
std::vector<Polygon> radialPieces(
  const AngledChain& inner,
  const AngledChain& outer,
  const vm::vec2d& center,
  size_t& dropped,
  bool keepOuterOnRay = false);
Chain snapToBox(Chain chain, const vm::bbox2d& box);
Chain snapClosedToBox(Chain chain, const vm::bbox2d& box);
Chain boxChain(const vm::bbox2d& box);

// Builders (ArchShapesBuilders.cpp)
bool flatUsesSplayedVoussoirs(const ArchProfile& profile);
ArchShapePieces flatArchPieces(
  const vm::bbox2d& box,
  double thickness,
  size_t perTurn,
  bool spandrel,
  const ArchProfile& profile);
ArchShapePieces bandPieces(
  const vm::bbox2d& box,
  double thickness,
  size_t perTurn,
  bool spandrel,
  const ArchProfile& profile);
ArchShapePieces keyholePieces(
  const vm::bbox2d& box,
  double thickness,
  size_t perTurn,
  bool spandrel,
  const ArchProfile& profile);
ArchShapePieces moonGatePieces(
  const vm::bbox2d& box,
  double thickness,
  size_t perTurn,
  bool spandrel,
  const ArchProfile& profile);
ArchShapePieces lintelPieces(
  const vm::bbox2d& box,
  double thickness,
  size_t perTurn,
  const ArchProfile& profile);

} // namespace tb::mdl::arch_detail

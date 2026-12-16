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
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tb::mdl
{
class Brush;
class BrushBuilder;

/** The underlying geometric curve family for an arch profile. */
enum class ArchBaseCurve
{
  Round,
  Flat,
  Segmental,
  Basket,
  Pointed,
  Tudor,
  Parabolic,
  Triangular,
  Inflexed,
  Keyhole,
  MoonGate,
  FlaredLintel,
};

/** Cultural-style prefixed presets for the single Arch preset dropdown. */
enum class ArchPreset
{
  // Round
  RoundSemicircular,
  RoundFlat,
  RoundSegmental,
  RoundThreeCentered,
  RoundPseudoThreeCentered,
  RoundFlorentine,
  RoundParabolic,
  RoundRampant,
  RoundTriangular,
  RoundShouldered,
  // Arabic
  ArabicRoundedHorseshoe,
  ArabicRegularHorseshoe,
  ArabicPointedHorseshoe,
  ArabicKeyhole,
  ArabicKeel,
  ArabicMultifoil,
  ArabicCinquefoil,
  // Gothic
  GothicPointed,
  GothicAcute,
  GothicDepressed,
  GothicPointedSegmental,
  GothicTudor,
  GothicPseudoFourCentered,
  GothicOgee,
  GothicOgeeFourCentered,
  GothicReverseOgee,
  GothicInflexed,
  GothicDraped,
  GothicSteppedDraped,
  GothicRoundTrefoil,
  GothicPointedTrefoil,
  GothicPointedCinquefoil,
  // Oriental
  OrientalArch,
  OrientalOnion,
  OrientalCusped,
  OrientalMoonGate,
  OrientalFlaredLintel,
};

/**
 * Unified parametric arch profile supporting composable modifiers (lobes, shoulders,
 * draping, keel, ogee, keystone) plus curve fine-tuning and special topologies.
 */
struct ArchProfile
{
  ArchPreset preset = ArchPreset::RoundSemicircular;
  ArchBaseCurve baseCurve = ArchBaseCurve::Round;

  // 6 primary adjustable modifiers
  size_t lobes = 0;           // 0 = off, 3..24 (trefoil=3, cinquefoil=5, multifoil=7..24)
  double lobeDepth = 50.0;    // 10..100%
  double shoulders = 0.0;     // 0..100% inward corbel/rounded shoulder bracket
  double draping = 0.0;       // 0..100% concave curtain drape
  size_t drapeSteps = 1;      // 1..3 (1 = Draped, 2 = Stepped Draped)
  double keel = 0.0;          // 0..100% lower convex haunch -> straight keel peak
  double ogee = 0.0;          // -100..+100% (+ = Ogee S-curve, - = Reverse Ogee)
  bool keystone = false;      // proud central crown voussoir brush
  double keystoneSize = 16.0; // 5..40% angular width & proud rise

  // Base curve fine-tuning
  double closing = 0.0;       // 0..60 deg horseshoe undercut
  bool batteredJambs = false; // Regular Horseshoe (inward-sloped) vs Rounded Horseshoe (vertical)
  double sharpness = 1.0;     // 0.50..3.00 (Depressed <0.8, Equilateral 1.0, Acute/Lancet 2.0+)
  double flatness = 35.0;     // 0..100% (Basket/Tudor flatness, Segmental sagitta)
  double rampant = 0.0;       // -50..+50% asymmetric left/right springing elevation
  double florentine = 0.0;    // 0..100% pointed outer extrados over round intrados

  // Special topology controls
  double sillHeight = 0.0;   // 0..1024 (MoonGate: 0 = flush walk-through)
  double flareHeight = 16.0; // 0..1024 (FlaredLintel eave tip rise)
  double flareLength = 48.0; // 0..1024 (FlaredLintel eave cantilever length)

  bool operator==(const ArchProfile&) const = default;
};

/** All presets in dropdown order. */
std::span<const ArchPreset> allArchPresets();

/** Cultural-style prefixed display name for the given preset. */
std::string_view archPresetDisplayName(ArchPreset preset);

/** Builds the default ArchProfile for the given preset. */
ArchProfile makeArchPresetProfile(ArchPreset preset);

/**
 * True only for an unmodified semicircular round arch, which preserves the bit-exact
 * BrushBuilder::createArch fast path.
 */
bool archProfileUsesLegacyRoundFastPath(const ArchProfile& profile);

/** Whether the spandrel (the fill between the arch and its bounds) applies. */
bool archProfileUsesSpandrel(const ArchProfile& profile);

/** Whether the band/post thickness applies to the given profile. */
bool archProfileUsesThickness(const ArchProfile& profile);

/** Predicates indicating which curve fine-tuning controls affect the given profile. */
bool archProfileUsesClosing(const ArchProfile& profile);
bool archProfileUsesBatteredJambs(const ArchProfile& profile);
bool archProfileUsesSharpness(const ArchProfile& profile);
bool archProfileUsesFlatness(const ArchProfile& profile);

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

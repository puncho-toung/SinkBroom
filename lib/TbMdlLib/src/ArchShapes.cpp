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

#include "mdl/ArchShapes.h"

#include "ArchShapes_local.h"

#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"

#include "kd/overload.h"

#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>
#include <variant>

namespace tb::mdl
{
using namespace arch_detail;

namespace
{

struct ArchAxes
{
  size_t tunnel;
  size_t span;
  size_t vertical;
};

ArchAxes archAxes(const vm::axis::type axis)
{
  switch (axis)
  {
  case vm::axis::x:
    return {vm::axis::x, vm::axis::y, vm::axis::z};
  case vm::axis::y:
    return {vm::axis::y, vm::axis::x, vm::axis::z};
  default: // vm::axis::z
    return {vm::axis::z, vm::axis::x, vm::axis::y};
  }
}

vm::vec3d archPoint(const ArchAxes& axes, const vm::vec2d& p, const double w)
{
  auto result = vm::vec3d{};
  result[axes.span] = p.x();
  result[axes.vertical] = p.y();
  result[axes.tunnel] = w;
  return result;
}

constexpr auto AllArchPresets = std::array{
  ArchPreset::RoundFlat,
  ArchPreset::RoundSegmental,
  ArchPreset::RoundPseudoThreeCentered,
  ArchPreset::RoundParabolic,
  ArchPreset::RoundTriangular,
  ArchPreset::RoundShouldered,
  ArchPreset::ArabicRoundedHorseshoe,
  ArchPreset::ArabicPointedHorseshoe,
  ArchPreset::ArabicKeyhole,
  ArchPreset::ArabicKeel,
  ArchPreset::ArabicMultifoil,
  ArchPreset::ArabicCinquefoil,
  ArchPreset::GothicPointed,
  ArchPreset::GothicTudor,
  ArchPreset::GothicPseudoFourCentered,
  ArchPreset::GothicOgee,
  ArchPreset::GothicReverseOgee,
  ArchPreset::GothicInflexed,
  ArchPreset::GothicDraped,
  ArchPreset::GothicSteppedDraped,
  ArchPreset::GothicRoundTrefoil,
  ArchPreset::GothicPointedTrefoil,
  ArchPreset::GothicPointedCinquefoil,
  ArchPreset::OrientalArch,
  ArchPreset::OrientalOnion,
  ArchPreset::OrientalCusped,
  ArchPreset::OrientalMoonGate,
  ArchPreset::OrientalFlaredLintel,
};

} // namespace

std::span<const ArchPreset> allArchPresets()
{
  return AllArchPresets;
}

std::string_view archPresetDisplayName(const ArchPreset preset)
{
  switch (preset)
  {
  case ArchPreset::RoundFlat:
    return "Flat";
  case ArchPreset::RoundSegmental:
    return "Round: Segmental";
  case ArchPreset::RoundPseudoThreeCentered:
    return "Round: Pseudo Three-Centered";
  case ArchPreset::RoundParabolic:
    return "Round: Parabolic";
  case ArchPreset::RoundTriangular:
    return "Round: Triangular";
  case ArchPreset::RoundShouldered:
    return "Round: Shouldered";
  case ArchPreset::ArabicRoundedHorseshoe:
    return "Rounded Arabic Horseshoe";
  case ArchPreset::ArabicPointedHorseshoe:
    return "Arabic: Pointed Horseshoe";
  case ArchPreset::ArabicKeyhole:
    return "Arabic: Keyhole";
  case ArchPreset::ArabicKeel:
    return "Arabic: Keel";
  case ArchPreset::ArabicMultifoil:
    return "Arabic: Multifoil";
  case ArchPreset::ArabicCinquefoil:
    return "Arabic: Cinquefoil";
  case ArchPreset::GothicPointed:
    return "Gothic: Pointed (Equilateral)";
  case ArchPreset::GothicTudor:
    return "Gothic: Four-Centered (Tudor)";
  case ArchPreset::GothicPseudoFourCentered:
    return "Gothic: Pseudo Four-Centered";
  case ArchPreset::GothicOgee:
    return "Gothic: Ogee";
  case ArchPreset::GothicReverseOgee:
    return "Gothic: Reverse Ogee";
  case ArchPreset::GothicInflexed:
    return "Gothic: Inflexed";
  case ArchPreset::GothicDraped:
    return "Gothic: Draped";
  case ArchPreset::GothicSteppedDraped:
    return "Gothic: Stepped Draped";
  case ArchPreset::GothicRoundTrefoil:
    return "Gothic: Round Trefoil";
  case ArchPreset::GothicPointedTrefoil:
    return "Gothic: Pointed Trefoil";
  case ArchPreset::GothicPointedCinquefoil:
    return "Gothic: Pointed Cinquefoil";
  case ArchPreset::OrientalArch:
    return "Oriental: Arch";
  case ArchPreset::OrientalOnion:
    return "Oriental: Onion";
  case ArchPreset::OrientalCusped:
    return "Oriental: Cusped";
  case ArchPreset::OrientalMoonGate:
    return "Oriental: Moon Gate";
  case ArchPreset::OrientalFlaredLintel:
    return "Oriental: Flared Lintel";
  }
  return "Round: Segmental";
}

ArchProfile makeArchPresetProfile(const ArchPreset preset)
{
  auto profile = ArchProfile{};
  profile.preset = preset;

  switch (preset)
  {
  case ArchPreset::RoundFlat:
    profile.baseCurve = ArchBaseCurve::Flat;
    break;
  case ArchPreset::RoundSegmental:
    profile.baseCurve = ArchBaseCurve::Segmental;
    profile.flatness = 60.0;
    break;
  case ArchPreset::RoundPseudoThreeCentered:
    profile.baseCurve = ArchBaseCurve::Basket;
    profile.flatness = 85.0;
    break;
  case ArchPreset::RoundParabolic:
    profile.baseCurve = ArchBaseCurve::Parabolic;
    break;
  case ArchPreset::RoundTriangular:
    profile.baseCurve = ArchBaseCurve::Triangular;
    break;
  case ArchPreset::RoundShouldered:
    profile.baseCurve = ArchBaseCurve::Flat;
    profile.shoulders = 55.0;
    break;
  case ArchPreset::ArabicRoundedHorseshoe:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.closing = 35.0;
    profile.batteredJambs = false;
    break;
  case ArchPreset::ArabicPointedHorseshoe:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.closing = 30.0;
    profile.sharpness = 1.25;
    profile.flatness = 0.0;
    break;
  case ArchPreset::ArabicKeyhole:
    profile.baseCurve = ArchBaseCurve::Keyhole;
    profile.closing = 45.0;
    break;
  case ArchPreset::ArabicKeel:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.keel = 75.0;
    break;
  case ArchPreset::ArabicMultifoil:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.lobes = 7;
    profile.lobeDepth = 65.0;
    break;
  case ArchPreset::ArabicCinquefoil:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.lobes = 5;
    profile.lobeDepth = 65.0;
    break;
  case ArchPreset::GothicPointed:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.sharpness = 1.0;
    profile.flatness = 0.0;
    break;
  case ArchPreset::GothicTudor:
    profile.baseCurve = ArchBaseCurve::Tudor;
    profile.flatness = 35.0;
    break;
  case ArchPreset::GothicPseudoFourCentered:
    profile.baseCurve = ArchBaseCurve::Tudor;
    profile.flatness = 90.0;
    break;
  case ArchPreset::GothicOgee:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.ogee = 65.0;
    profile.flatness = 25.0;
    break;
  case ArchPreset::GothicReverseOgee:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.ogee = -65.0;
    break;
  case ArchPreset::GothicInflexed:
    profile.baseCurve = ArchBaseCurve::Inflexed;
    break;
  case ArchPreset::GothicDraped:
    profile.baseCurve = ArchBaseCurve::Flat;
    profile.draping = 65.0;
    profile.drapeSteps = 1;
    break;
  case ArchPreset::GothicSteppedDraped:
    profile.baseCurve = ArchBaseCurve::Flat;
    profile.draping = 65.0;
    profile.drapeSteps = 2;
    break;
  case ArchPreset::GothicRoundTrefoil:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.lobes = 3;
    profile.lobeDepth = 65.0;
    break;
  case ArchPreset::GothicPointedTrefoil:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.sharpness = 1.0;
    profile.flatness = 0.0;
    profile.lobes = 3;
    profile.lobeDepth = 65.0;
    break;
  case ArchPreset::GothicPointedCinquefoil:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.sharpness = 1.0;
    profile.flatness = 0.0;
    profile.lobes = 5;
    profile.lobeDepth = 65.0;
    break;
  case ArchPreset::OrientalArch:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.keel = 65.0;
    profile.closing = 15.0;
    profile.flatness = 0.0;
    break;
  case ArchPreset::OrientalOnion:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.ogee = 75.0;
    profile.closing = 35.0;
    break;
  case ArchPreset::OrientalCusped:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.sharpness = 1.0;
    profile.flatness = 0.0;
    profile.lobes = 9;
    profile.lobeDepth = 50.0;
    break;
  case ArchPreset::OrientalMoonGate:
    profile.baseCurve = ArchBaseCurve::MoonGate;
    profile.sillHeight = 0.0;
    break;
  case ArchPreset::OrientalFlaredLintel:
    profile.baseCurve = ArchBaseCurve::FlaredLintel;
    profile.flareHeight = 16.0;
    profile.flareLength = 48.0;
    break;
  }

  return profile;
}

bool archProfileUsesLegacyRoundFastPath(const ArchProfile& profile)
{
  return profile.baseCurve == ArchBaseCurve::Round && profile.lobes < 3
         && std::abs(profile.shoulders) <= 1e-6 && std::abs(profile.draping) <= 1e-6
         && std::abs(profile.keel) <= 1e-6 && std::abs(profile.ogee) <= 1e-6
         && !profile.keystone && std::abs(profile.closing) <= 1e-6
         && std::abs(profile.rampant) <= 1e-6 && std::abs(profile.florentine) <= 1e-6;
}

bool archProfileUsesSpandrel(const ArchProfile& profile)
{
  return profile.baseCurve != ArchBaseCurve::FlaredLintel;
}

bool archProfileUsesThickness(const ArchProfile&)
{
  return true;
}

bool archProfileUsesClosing(const ArchProfile& profile)
{
  if (
    profile.baseCurve == ArchBaseCurve::MoonGate
    || profile.baseCurve == ArchBaseCurve::FlaredLintel)
  {
    return false;
  }
  if (profile.shoulders > 1e-6 || std::abs(profile.rampant) > 1e-6)
  {
    return false;
  }
  if (profile.ogee < -1e-6)
  {
    return false;
  }
  return profile.baseCurve == ArchBaseCurve::Round
         || profile.baseCurve == ArchBaseCurve::Pointed
         || profile.baseCurve == ArchBaseCurve::Keyhole || profile.keel > 1e-6
         || profile.ogee > 1e-6;
}

bool archProfileUsesBatteredJambs(const ArchProfile& profile)
{
  return profile.baseCurve == ArchBaseCurve::Round && profile.closing > 1e-6
         && profile.keel <= 1e-6 && std::abs(profile.ogee) <= 1e-6
         && profile.shoulders <= 1e-6 && std::abs(profile.rampant) <= 1e-6;
}

bool archProfileUsesSharpness(const ArchProfile& profile)
{
  return profile.baseCurve == ArchBaseCurve::Pointed && profile.keel <= 1e-6
         && std::abs(profile.ogee) <= 1e-6;
}

bool archProfileUsesFlatness(const ArchProfile& profile)
{
  if (profile.keel > 1e-6 || profile.ogee < -1e-6)
  {
    return false;
  }
  if (profile.ogee > 1e-6)
  {
    return profile.baseCurve == ArchBaseCurve::Tudor;
  }
  return profile.baseCurve == ArchBaseCurve::Segmental
         || profile.baseCurve == ArchBaseCurve::Basket
         || profile.baseCurve == ArchBaseCurve::Tudor
         || (profile.baseCurve == ArchBaseCurve::Pointed && profile.closing <= 1e-6);
}

size_t archSegmentsPerTurn(const CircleShape& circleShape)
{
  return std::visit(
    kdl::overload(
      [](const EdgeAlignedCircle& c) { return std::max(size_t{3}, c.numSides); },
      [](const VertexAlignedCircle& c) { return std::max(size_t{3}, c.numSides); },
      [](const ScalableCircle& c) {
        return size_t{12} << std::min(c.precision, size_t{3});
      }),
    circleShape);
}

ArchShapePieces makeArchShapePieces(
  const vm::bbox2d& box,
  const double thickness,
  const size_t segmentsPerTurn,
  const bool spandrel,
  const ArchProfile& profile)
{
  // The bounds are often degenerate mid-drag; emit nothing rather than erroring.
  if (box.size().x() < 1.0 || box.size().y() < 1.0)
  {
    return {};
  }

  const auto perTurn = std::clamp(segmentsPerTurn, size_t{3}, size_t{256});
  switch (profile.baseCurve)
  {
  case ArchBaseCurve::MoonGate:
    return moonGatePieces(box, thickness, perTurn, spandrel, profile);
  case ArchBaseCurve::FlaredLintel:
    return lintelPieces(box, thickness, perTurn, profile);
  case ArchBaseCurve::Keyhole:
    return keyholePieces(box, thickness, perTurn, spandrel, profile);
  case ArchBaseCurve::Flat:
    if (flatUsesSplayedVoussoirs(profile))
    {
      return flatArchPieces(box, thickness, perTurn, spandrel, profile);
    }
    break;
  case ArchBaseCurve::Round:
  case ArchBaseCurve::Segmental:
  case ArchBaseCurve::Basket:
  case ArchBaseCurve::Pointed:
  case ArchBaseCurve::Tudor:
  case ArchBaseCurve::Parabolic:
  case ArchBaseCurve::Triangular:
  case ArchBaseCurve::Inflexed:
    break;
  }
  return bandPieces(box, thickness, perTurn, spandrel, profile);
}

std::vector<std::vector<vm::vec3d>> makeArchShapeBrushPoints(
  const vm::bbox3d& bounds,
  const double thickness,
  const CircleShape& circleShape,
  const vm::axis::type axis,
  const bool spandrel,
  const ArchProfile& profile,
  size_t* dropped)
{
  const auto axes = archAxes(axis);
  const auto wMin = bounds.min[axes.tunnel];
  const auto wMax = bounds.max[axes.tunnel];
  const auto depth = wMax - wMin;
  if (depth < MinEdge)
  {
    if (dropped)
    {
      *dropped = 0u;
    }
    return {};
  }

  const auto box = vm::bbox2d{
    {bounds.min[axes.span], bounds.min[axes.vertical]},
    {bounds.max[axes.span], bounds.max[axes.vertical]}};
  const auto pieces = makeArchShapePieces(
    box, thickness, archSegmentsPerTurn(circleShape), spandrel, profile);

  auto result = std::vector<std::vector<vm::vec3d>>{};
  auto droppedCount = pieces.dropped;
  const auto extrude = [&](const auto& polygons) {
    for (const auto& rawPolygon : polygons)
    {
      const auto polygon = simplifyForBrush(rawPolygon, depth);
      if (polygon.empty())
      {
        ++droppedCount;
        continue;
      }
      auto points = std::vector<vm::vec3d>{};
      points.reserve(polygon.size() * 2);
      for (const auto& p : polygon)
      {
        points.push_back(archPoint(axes, p, wMin));
        points.push_back(archPoint(axes, p, wMax));
      }
      result.push_back(std::move(points));
    }
  };
  extrude(pieces.arch);
  extrude(pieces.spandrel);
  if (dropped)
  {
    *dropped = droppedCount;
  }
  return result;
}

Result<std::vector<Brush>> createArchShapeBrushes(
  const BrushBuilder& builder,
  const vm::bbox3d& bounds,
  const double thickness,
  const CircleShape& circleShape,
  const vm::axis::type axis,
  const bool spandrel,
  const ArchProfile& profile,
  const std::string& materialName,
  size_t* dropped)
{
  auto brushes = std::vector<Brush>{};
  for (const auto& points : makeArchShapeBrushPoints(
         bounds, thickness, circleShape, axis, spandrel, profile, dropped))
  {
    if (auto brush = builder.createBrush(points, materialName); brush.is_success())
    {
      brushes.push_back(std::move(brush.value()));
    }
    else if (dropped)
    {
      ++(*dropped);
    }
  }
  return Result<std::vector<Brush>>{std::move(brushes)};
}

} // namespace tb::mdl

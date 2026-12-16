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
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/CatchConfig.h"
#include "mdl/MapFormat.h"
#include "mdl/Polyhedron3.h"

#include "kd/ranges/to.h"

#include "vm/bbox.h"
#include "vm/bbox_io.h" // IWYU pragma: keep
#include "vm/constants.h"
#include "vm/vec.h"
#include "vm/vec_io.h" // IWYU pragma: keep

#include <algorithm>
#include <cmath>
#include <ranges>
#include <sstream>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace
{

using Polygon = std::vector<vm::vec2d>;

double cross2(const vm::vec2d& a, const vm::vec2d& b)
{
  return a.x() * b.y() - a.y() * b.x();
}

double area(const Polygon& polygon)
{
  auto result = 0.0;
  for (size_t i = 0; i < polygon.size(); ++i)
  {
    result += cross2(polygon[i], polygon[(i + 1) % polygon.size()]);
  }
  return result / 2.0;
}

Polygon clip(const Polygon& polygon, const vm::vec2d& a, const vm::vec2d& b)
{
  auto result = Polygon{};
  const auto side = [&](const vm::vec2d& p) { return cross2(b - a, p - a); };
  for (size_t i = 0; i < polygon.size(); ++i)
  {
    const auto& p = polygon[i];
    const auto& q = polygon[(i + 1) % polygon.size()];
    const auto sp = side(p);
    const auto sq = side(q);
    if (sp >= 0.0)
    {
      result.push_back(p);
    }
    if ((sp >= 0.0) != (sq >= 0.0))
    {
      result.push_back(p + (q - p) * (sp / (sp - sq)));
    }
  }
  return result;
}

double overlapArea(const Polygon& p, const Polygon& q)
{
  auto result = p;
  for (size_t i = 0; i < q.size() && result.size() >= 3; ++i)
  {
    result = clip(result, q[i], q[(i + 1) % q.size()]);
  }
  return result.size() >= 3 ? area(result) : 0.0;
}

bool pointInPolygon(const Polygon& polygon, const vm::vec2d& p)
{
  for (size_t i = 0; i < polygon.size(); ++i)
  {
    const auto& a = polygon[i];
    const auto& b = polygon[(i + 1) % polygon.size()];
    if (cross2(b - a, p - a) < -1e-6)
    {
      return false;
    }
  }
  return true;
}

bool pointInAny(const std::vector<Polygon>& polygons, const vm::vec2d& p)
{
  return std::ranges::any_of(
    polygons, [&](const auto& poly) { return pointInPolygon(poly, p); });
}

vm::bbox2d polygonBounds(const Polygon& polygon)
{
  auto result = vm::bbox2d{polygon.front(), polygon.front()};
  for (const auto& p : polygon)
  {
    result = merge(result, p);
  }
  return result;
}

std::string describe(const Polygon& polygon)
{
  auto str = std::stringstream{};
  for (const auto& p : polygon)
  {
    str << "(" << p.x() << ", " << p.y() << ") ";
  }
  return str.str();
}

// Every piece convex, counter-clockwise, inside the box, without short edges or slivers,
// and no two pieces overlapping. Returns the total area.
double checkPieces(const ArchShapePieces& pieces, const vm::bbox2d& box)
{
  auto all = pieces.arch;
  all.insert(all.end(), pieces.spandrel.begin(), pieces.spandrel.end());

  auto total = 0.0;
  for (const auto& polygon : all)
  {
    INFO(describe(polygon));
    REQUIRE(polygon.size() >= 3u);
    CHECK(area(polygon) > 0.0);
    total += area(polygon);

    for (size_t i = 0; i < polygon.size(); ++i)
    {
      const auto& a = polygon[i];
      const auto& b = polygon[(i + 1) % polygon.size()];
      const auto& c = polygon[(i + 2) % polygon.size()];
      CHECK(vm::length(b - a) >= 0.5 - 1e-9);
      CHECK(cross2(b - a, c - b) >= -1e-9 * vm::length(b - a) * vm::length(c - b));

      CHECK(a.x() >= box.min.x() - 1e-6);
      CHECK(a.x() <= box.max.x() + 1e-6);
      CHECK(a.y() >= box.min.y() - 1e-6);
      CHECK(a.y() <= box.max.y() + 1e-6);
    }
  }

  const auto bounds =
    all | std::views::transform(polygonBounds) | kdl::ranges::to<std::vector>();
  for (size_t i = 0; i < all.size(); ++i)
  {
    for (size_t j = i + 1; j < all.size(); ++j)
    {
      if (
        bounds[i].max.x() <= bounds[j].min.x() || bounds[j].max.x() <= bounds[i].min.x()
        || bounds[i].max.y() <= bounds[j].min.y()
        || bounds[j].max.y() <= bounds[i].min.y())
      {
        continue;
      }
      const auto overlap = overlapArea(all[i], all[j]);
      if (overlap > 1e-3)
      {
        INFO(describe(all[i]));
        INFO(describe(all[j]));
        CHECK(overlap <= 1e-3);
      }
    }
  }

  CHECK(total <= box.volume() + 1e-3);
  return total;
}

double polyhedronVolume(const Polyhedron3& poly)
{
  if (!poly.polyhedron() || !poly.closed())
  {
    return 0.0;
  }
  const auto origin = poly.bounds().center();
  auto sixVolume = 0.0;
  for (const auto* face : poly.faces())
  {
    const auto verts = face->vertexPositions();
    for (size_t i = 1; i + 1 < verts.size(); ++i)
    {
      sixVolume +=
        vm::dot(verts[0] - origin, vm::cross(verts[i] - origin, verts[i + 1] - origin));
    }
  }
  return std::abs(sixVolume) / 6.0;
}

double polyhedronArea(const Polyhedron3& poly)
{
  auto result = 0.0;
  for (const auto* face : poly.faces())
  {
    const auto verts = face->vertexPositions();
    for (size_t i = 1; i + 1 < verts.size(); ++i)
    {
      result += vm::length(vm::cross(verts[i] - verts[0], verts[i + 1] - verts[0])) / 2.0;
    }
  }
  return result;
}

std::vector<Brush> checkBrushes(
  const vm::bbox3d& bounds,
  const double thickness,
  const CircleShape& circleShape,
  const vm::axis::type axis,
  const bool spandrel,
  const ArchProfile& profile,
  const bool checkOverlap)
{
  const auto worldBounds = vm::bbox3d{8192.0};
  const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};

  const auto points =
    makeArchShapeBrushPoints(bounds, thickness, circleShape, axis, spandrel, profile);
  REQUIRE(!points.empty());

  auto brushes = std::vector<Brush>{};
  auto polyhedra = std::vector<Polyhedron3>{};
  for (const auto& p : points)
  {
    auto brush = builder.createBrush(p, "stone");
    REQUIRE(brush.is_success());
    CHECK(brush.value().closed());
    CHECK(brush.value().faceCount() >= 5u);
    CHECK(bounds.expand(1e-6).contains(brush.value().bounds()));
    for (const auto* edge : brush.value().edges())
    {
      CHECK(vm::length(edge->vector()) >= 0.5 - 1e-6);
    }
    for (const auto& face : brush.value().faces())
    {
      for (const auto& v : brush.value().vertexPositions())
      {
        CHECK(face.boundary().point_status(v, 1e-6) != vm::plane_status::above);
      }
    }
    polyhedra.emplace_back(brush.value().vertexPositions());
    brushes.push_back(std::move(brush.value()));
  }

  if (checkOverlap)
  {
    for (size_t i = 0; i < polyhedra.size(); ++i)
    {
      for (size_t j = i + 1; j < polyhedra.size(); ++j)
      {
        if (!polyhedra[i].bounds().intersects(polyhedra[j].bounds()))
        {
          continue;
        }
        const auto intersection = polyhedra[i].intersect(polyhedra[j]);
        const auto volume = polyhedronVolume(intersection);
        CAPTURE(volume);
        CHECK((volume <= 0.05 || volume / polyhedronArea(intersection) <= 1e-3));
      }
    }
  }

  const auto result = createArchShapeBrushes(
    builder, bounds, thickness, circleShape, axis, spandrel, profile, "stone");
  REQUIRE(result.is_success());
  CHECK(result.value().size() == brushes.size());

  return brushes;
}

} // namespace

TEST_CASE("ArchShapes.presetMetadataAndFastPath")
{
  const auto presets = allArchPresets();
  CHECK(presets.size() == 28u);
  CHECK(presets.front() == ArchPreset::RoundFlat);

  const auto defaultProfile = ArchProfile{};
  CHECK(defaultProfile == makeArchPresetProfile(ArchPreset::RoundSegmental));
  CHECK(defaultProfile.preset == ArchPreset::RoundSegmental);
  CHECK(defaultProfile.baseCurve == ArchBaseCurve::Segmental);
  CHECK(defaultProfile.flatness == 60.0);
  CHECK_FALSE(archProfileUsesLegacyRoundFastPath(defaultProfile));

  CHECK(archPresetDisplayName(ArchPreset::RoundFlat) == "Flat");
  CHECK(
    archPresetDisplayName(ArchPreset::ArabicRoundedHorseshoe)
    == "Rounded Arabic Horseshoe");
  CHECK(archPresetDisplayName(ArchPreset::GothicOgee) == "Gothic: Ogee");

  for (const auto preset : presets)
  {
    const auto name = archPresetDisplayName(preset);
    CHECK(!name.empty());
    CHECK(
      (name == "Flat" || name == "Rounded Arabic Horseshoe"
       || name.starts_with("Round: ") || name.starts_with("Arabic: ")
       || name.starts_with("Gothic: ") || name.starts_with("Oriental: ")));

    const auto profile = makeArchPresetProfile(preset);
    CHECK(profile.preset == preset);
    CHECK(archProfileUsesThickness(profile));
    if (preset == ArchPreset::OrientalFlaredLintel)
    {
      CHECK_FALSE(archProfileUsesSpandrel(profile));
    }
    else
    {
      CHECK(archProfileUsesSpandrel(profile));
    }
  }

  auto roundProfile = ArchProfile{};
  roundProfile.baseCurve = ArchBaseCurve::Round;
  CHECK(archProfileUsesLegacyRoundFastPath(roundProfile));

  auto modified = roundProfile;
  modified.keystone = true;
  CHECK_FALSE(archProfileUsesLegacyRoundFastPath(modified));

  modified = roundProfile;
  modified.lobes = 3;
  CHECK_FALSE(archProfileUsesLegacyRoundFastPath(modified));

  modified = roundProfile;
  modified.shoulders = 25.0;
  CHECK_FALSE(archProfileUsesLegacyRoundFastPath(modified));

  modified = roundProfile;
  modified.draping = 40.0;
  CHECK_FALSE(archProfileUsesLegacyRoundFastPath(modified));

  modified = roundProfile;
  modified.keel = 50.0;
  CHECK_FALSE(archProfileUsesLegacyRoundFastPath(modified));

  modified = roundProfile;
  modified.ogee = -40.0;
  CHECK_FALSE(archProfileUsesLegacyRoundFastPath(modified));

  CHECK(archSegmentsPerTurn(EdgeAlignedCircle{8}) == 8u);
  CHECK(archSegmentsPerTurn(VertexAlignedCircle{24}) == 24u);
  CHECK(archSegmentsPerTurn(ScalableCircle{2}) == 48u);
}

TEST_CASE("ArchShapes.everyPresetBuildsValidDisjointGroundedGeometry")
{
  const auto box2d = vm::bbox2d{{-100, 10}, {140, 210}};
  const auto box3d = vm::bbox3d{{-128, -32, 0}, {128, 32, 192}};

  for (const auto preset : allArchPresets())
  {
    const auto presetName = std::string{archPresetDisplayName(preset)};
    CAPTURE(presetName);

    for (const auto keystone : {false, true})
    {
      auto profile = makeArchPresetProfile(preset);
      profile.keystone = keystone;

      for (const auto spandrel : {false, true})
      {
        CAPTURE(keystone, spandrel);

        const auto pieces = makeArchShapePieces(box2d, 16.0, 24, spandrel, profile);
        REQUIRE(!pieces.arch.empty());
        checkPieces(pieces, box2d);

        // Every arch preset touches box.min.y(), box.max.y(), box.min.x(), box.max.x()
        auto archBounds = polygonBounds(pieces.arch.front());
        for (const auto& poly : pieces.arch)
        {
          archBounds = merge(archBounds, polygonBounds(poly));
        }
        CHECK(std::abs(archBounds.min.y() - box2d.min.y()) < 1e-6);
        CHECK(std::abs(archBounds.max.y() - box2d.max.y()) < 1e-6);
        CHECK(std::abs(archBounds.min.x() - box2d.min.x()) < 1e-6);
        CHECK(std::abs(archBounds.max.x() - box2d.max.x()) < 1e-6);

        if (!archProfileUsesSpandrel(profile))
        {
          CHECK(pieces.spandrel.empty());
        }

        // Full 3D brush + pairwise overlap verification
        checkBrushes(
          box3d, 16.0, EdgeAlignedCircle{16}, vm::axis::y, spandrel, profile, true);
      }
    }
  }
}

TEST_CASE("ArchShapes.moonGateFlushWalkThroughAndRaisedSill")
{
  const auto box = vm::bbox2d{{0, 0}, {256, 256}};
  const auto cx = box.center().x();

  SECTION("sillHeight == 0 creates a flat-bottomed portal with flush walk-through gap")
  {
    auto profile = makeArchPresetProfile(ArchPreset::OrientalMoonGate);
    profile.sillHeight = 0.0;

    for (const auto spandrel : {false, true})
    {
      CAPTURE(spandrel);
      const auto pieces = makeArchShapePieces(box, 16.0, 24, spandrel, profile);
      REQUIRE(!pieces.arch.empty());
      checkPieces(pieces, box);

      auto archBounds = polygonBounds(pieces.arch.front());
      for (const auto& poly : pieces.arch)
      {
        archBounds = merge(archBounds, polygonBounds(poly));
      }
      CHECK(std::abs(archBounds.min.y() - box.min.y()) < 1e-6);
      CHECK(std::abs(archBounds.max.y() - box.max.y()) < 1e-6);

      // Flush walk-through: centre at floor + 1 is open space (neither arch nor spandrel)
      CHECK_FALSE(pointInAny(pieces.arch, vm::vec2d{cx, box.min.y() + 1.0}));
      CHECK_FALSE(pointInAny(pieces.spandrel, vm::vec2d{cx, box.min.y() + 1.0}));
    }
  }

  SECTION("sillHeight == 16 builds a solid sill curb up to box.min.y() + 16")
  {
    auto profile = makeArchPresetProfile(ArchPreset::OrientalMoonGate);
    profile.sillHeight = 16.0;

    const auto pieces = makeArchShapePieces(box, 16.0, 24, false, profile);
    REQUIRE(!pieces.arch.empty());
    checkPieces(pieces, box);

    CHECK(pointInAny(pieces.arch, vm::vec2d{cx, box.min.y() + 8.0}));
    CHECK_FALSE(pointInAny(pieces.arch, vm::vec2d{cx, box.min.y() + 32.0}));
  }

  SECTION("spandrel seals at high side counts without overlap")
  {
    auto profile = makeArchPresetProfile(ArchPreset::OrientalMoonGate);
    for (const auto sides : {size_t{48}, size_t{95}, size_t{96}})
    {
      CAPTURE(sides);
      const auto pieces = makeArchShapePieces(box, 1024.0, sides, true, profile);
      CHECK(pieces.dropped == 0u);
      const auto total = checkPieces(pieces, box);
      CHECK(std::abs(total - box.volume()) < 1e-3);
    }
  }

  SECTION("lobes and keystone compose cleanly on Moon Gate")
  {
    auto profile = makeArchPresetProfile(ArchPreset::OrientalMoonGate);
    profile.lobes = 5;
    profile.lobeDepth = 60.0;
    profile.keystone = true;

    const auto pieces = makeArchShapePieces(box, 16.0, 24, true, profile);
    REQUIRE(!pieces.arch.empty());
    checkPieces(pieces, box);
  }
}

TEST_CASE("ArchShapes.flaredLintelPostAndLintelGateway")
{
  const auto box = vm::bbox2d{{0, 0}, {256, 192}};
  const auto cx = box.center().x();

  SECTION("two supporting posts reach box.min.y() with clear portal opening between them")
  {
    auto profile = makeArchPresetProfile(ArchPreset::OrientalFlaredLintel);
    profile.flareHeight = 16.0;
    profile.flareLength = 48.0;

    const auto pieces = makeArchShapePieces(box, 16.0, 24, false, profile);
    REQUIRE(!pieces.arch.empty());
    CHECK(pieces.spandrel.empty());
    checkPieces(pieces, box);

    auto bounds = polygonBounds(pieces.arch.front());
    for (const auto& poly : pieces.arch)
    {
      bounds = merge(bounds, polygonBounds(poly));
    }
    CHECK(std::abs(bounds.min.x() - box.min.x()) < 1e-6);
    CHECK(std::abs(bounds.max.x() - box.max.x()) < 1e-6);
    CHECK(std::abs(bounds.min.y() - box.min.y()) < 1e-6);
    CHECK(std::abs(bounds.max.y() - box.max.y()) < 1e-6);

    // Clear portal opening in the middle near the floor
    CHECK_FALSE(pointInAny(pieces.arch, vm::vec2d{cx, box.min.y() + 8.0}));

    // Count distinct pieces touching box.min.y() — exactly two supporting posts
    size_t floorPieces = 0;
    for (const auto& poly : pieces.arch)
    {
      if (std::abs(polygonBounds(poly).min.y() - box.min.y()) < 1e-6)
      {
        ++floorPieces;
      }
    }
    CHECK(floorPieces == 2u);
  }

  SECTION("thickness controls post width and beam depth")
  {
    const auto profile = makeArchPresetProfile(ArchPreset::OrientalFlaredLintel);
    const auto thin = makeArchShapePieces(box, 8.0, 24, false, profile);
    const auto thick = makeArchShapePieces(box, 32.0, 24, false, profile);
    const auto thinArea = checkPieces(thin, box);
    const auto thickArea = checkPieces(thick, box);
    CHECK(thickArea > thinArea * 2.0);
  }

  SECTION("long flared lintel tunnel keeps all brushes cleanly")
  {
    const auto profile = makeArchPresetProfile(ArchPreset::OrientalFlaredLintel);
    const auto worldBounds = vm::bbox3d{131072.0};
    const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};

    const auto buildCount = [&](const vm::bbox3d& bounds) {
      auto dropped = size_t{0};
      const auto res = createArchShapeBrushes(
        builder,
        bounds,
        16.0,
        EdgeAlignedCircle{48},
        vm::axis::y,
        false,
        profile,
        "stone",
        &dropped);
      REQUIRE(res.is_success());
      CHECK(dropped == 0u);
      CHECK(!res.value().empty());
      for (const auto& brush : res.value())
      {
        CHECK(brush.closed());
        CHECK(bounds.expand(1e-4).contains(brush.bounds()));
      }
      return res.value().size();
    };

    const auto shortCount = buildCount(vm::bbox3d{{-64, 0, 0}, {64, 64, 192}});
    const auto longCount = buildCount(vm::bbox3d{{-64, -32768, 0}, {64, 32768, 192}});
    CHECK(shortCount == longCount);
  }
}

TEST_CASE("ArchShapes.composableModifiers")
{
  const auto box = vm::bbox2d{{-128, 0}, {128, 192}};
  const auto box3d = vm::bbox3d{{-128, -32, 0}, {128, 32, 192}};

  auto cases = std::vector<std::pair<std::string, ArchProfile>>{};
  const auto add = [&](std::string label, auto mutator) {
    auto p = ArchProfile{};
    p.baseCurve = ArchBaseCurve::Round;
    mutator(p);
    cases.emplace_back(std::move(label), std::move(p));
  };

  add("lobes", [](ArchProfile& p) {
    p.lobes = 7;
    p.lobeDepth = 65.0;
  });
  add("shoulders", [](ArchProfile& p) { p.shoulders = 60.0; });
  add("draping1", [](ArchProfile& p) {
    p.draping = 70.0;
    p.drapeSteps = 1;
  });
  add("draping2", [](ArchProfile& p) {
    p.draping = 70.0;
    p.drapeSteps = 2;
  });
  add("keel", [](ArchProfile& p) { p.keel = 80.0; });
  add("ogeePositive", [](ArchProfile& p) { p.ogee = 75.0; });
  add("ogeeNegative", [](ArchProfile& p) { p.ogee = -75.0; });
  add("keystone", [](ArchProfile& p) {
    p.keystone = true;
    p.keystoneSize = 20.0;
  });
  add("closingRounded", [](ArchProfile& p) {
    p.closing = 40.0;
    p.batteredJambs = false;
  });
  add("closingBattered", [](ArchProfile& p) {
    p.closing = 40.0;
    p.batteredJambs = true;
  });
  add("rampantPos", [](ArchProfile& p) { p.rampant = 35.0; });
  add("rampantNeg", [](ArchProfile& p) { p.rampant = -35.0; });
  add("florentine", [](ArchProfile& p) { p.florentine = 70.0; });
  add("combinedPointedLobedKeystone", [](ArchProfile& p) {
    p.baseCurve = ArchBaseCurve::Pointed;
    p.sharpness = 1.25;
    p.flatness = 0.0;
    p.lobes = 5;
    p.lobeDepth = 55.0;
    p.keystone = true;
  });

  for (const auto& [label, profile] : cases)
  {
    CAPTURE(label);
    for (const auto spandrel : {false, true})
    {
      const auto pieces = makeArchShapePieces(box, 16.0, 24, spandrel, profile);
      REQUIRE(!pieces.arch.empty());
      checkPieces(pieces, box);
    }
    checkBrushes(box3d, 16.0, EdgeAlignedCircle{16}, vm::axis::y, true, profile, true);
  }
}

TEST_CASE("ArchShapes.spandrelFillsTheBoxAroundASolidArch")
{
  const auto box = vm::bbox2d{{0, 0}, {256, 128}};
  for (const auto preset : allArchPresets())
  {
    const auto profile = makeArchPresetProfile(preset);
    if (!archProfileUsesSpandrel(profile))
    {
      continue;
    }
    CAPTURE(std::string{archPresetDisplayName(preset)});
    const auto pieces = makeArchShapePieces(box, 1024.0, 24, true, profile);
    const auto total = checkPieces(pieces, box);
    CHECK(total >= box.volume() * 0.98);
    CHECK(total <= box.volume() + 1e-3);
  }
}

TEST_CASE("ArchShapes.degenerateBoundsGiveNothing")
{
  for (const auto preset : allArchPresets())
  {
    const auto profile = makeArchPresetProfile(preset);
    CHECK(makeArchShapeBrushPoints(
            vm::bbox3d{{-128, -64, 0}, {128, 64, 0}},
            16.0,
            EdgeAlignedCircle{8},
            vm::axis::y,
            true,
            profile)
            .empty());
    CHECK(makeArchShapeBrushPoints(
            vm::bbox3d{{-128, 0, 0}, {128, 0, 64}},
            16.0,
            EdgeAlignedCircle{8},
            vm::axis::y,
            true,
            profile)
            .empty());
    CHECK(makeArchShapeBrushPoints(
            vm::bbox3d{{0, -64, 0}, {0, 64, 64}},
            16.0,
            EdgeAlignedCircle{8},
            vm::axis::x,
            true,
            profile)
            .empty());
  }
}

TEST_CASE("ArchShapes.tudorFlatnessFlattensCrown")
{
  const auto box = vm::bbox2d{{0, 0}, {256, 256}};
  const auto apex = vm::vec2d{128.0, 256.0};
  const auto apexAngleDegrees = [&](const ArchProfile& profile) {
    const auto pieces = makeArchShapePieces(box, 16.0, 48, false, profile);
    checkPieces(pieces, box);

    auto leftEdgeFound = false;
    auto angleDeg = 0.0;
    for (const auto& polygon : pieces.arch)
    {
      const auto n = polygon.size();
      for (size_t i = 0; i < n; ++i)
      {
        const auto& a = polygon[i];
        const auto& b = polygon[(i + 1) % n];
        if (vm::length(a - apex) < 1e-6 && b.x() < apex.x() - 1e-6)
        {
          const auto dx = apex.x() - b.x();
          const auto dy = apex.y() - b.y();
          angleDeg = 2.0 * std::atan2(dx, dy) * 180.0 / vm::Cd::pi();
          leftEdgeFound = true;
        }
      }
    }
    REQUIRE(leftEdgeFound);
    return angleDeg;
  };

  auto tudor0 = makeArchPresetProfile(ArchPreset::GothicTudor);
  tudor0.flatness = 0.0;

  auto tudor50 = tudor0;
  tudor50.flatness = 50.0;

  auto tudor100 = tudor0;
  tudor100.flatness = 100.0;

  const auto pointed = makeArchPresetProfile(ArchPreset::GothicPointed);

  const auto angle0 = apexAngleDegrees(tudor0);
  const auto angle50 = apexAngleDegrees(tudor50);
  const auto angle100 = apexAngleDegrees(tudor100);
  const auto pointedAngle = apexAngleDegrees(pointed);

  CHECK(angle0 < angle50);
  CHECK(angle50 < angle100);
  CHECK(angle50 > pointedAngle);
  CHECK(angle100 > 165.0);
}

TEST_CASE("ArchShapes.extremeProportionsBuildCleanBrushes")
{
  const auto worldBounds = vm::bbox3d{131072.0};
  const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};

  const auto verify = [&](
                        const vm::bbox3d& bounds,
                        const double thickness,
                        const CircleShape& circleShape,
                        const vm::axis::type axis,
                        const bool spandrel,
                        const ArchProfile& profile,
                        const bool expectNonEmpty) {
    auto dropped = size_t{0};
    const auto points = makeArchShapeBrushPoints(
      bounds, thickness, circleShape, axis, spandrel, profile, &dropped);
    if (expectNonEmpty)
    {
      REQUIRE(!points.empty());
    }

    auto polyhedra = std::vector<Polyhedron3>{};
    for (const auto& p : points)
    {
      auto brush = builder.createBrush(p, "stone");
      REQUIRE(brush.is_success());
      CHECK(brush.value().closed());
      CHECK(brush.value().faceCount() >= 5u);
      CHECK(bounds.expand(1e-4).contains(brush.value().bounds()));
      for (const auto* edge : brush.value().edges())
      {
        CHECK(vm::length(edge->vector()) >= 0.5 - 1e-4);
      }
      polyhedra.emplace_back(brush.value().vertexPositions());
    }

    for (size_t i = 0; i < polyhedra.size(); ++i)
    {
      for (size_t j = i + 1; j < polyhedra.size(); ++j)
      {
        if (!polyhedra[i].bounds().intersects(polyhedra[j].bounds()))
        {
          continue;
        }
        const auto intersection = polyhedra[i].intersect(polyhedra[j]);
        const auto volume = polyhedronVolume(intersection);
        CHECK((volume <= 0.05 || volume / polyhedronArea(intersection) <= 1e-3));
      }
    }

    auto createDropped = size_t{0};
    const auto result = createArchShapeBrushes(
      builder, bounds, thickness, circleShape, axis, spandrel, profile, "stone", &createDropped);
    REQUIRE(result.is_success());
    CHECK(result.value().size() == polyhedra.size());
    CHECK(createDropped == dropped);
  };

  SECTION("Pointed wide shallow long tunnel")
  {
    auto profile = makeArchPresetProfile(ArchPreset::GothicPointed);
    profile.sharpness = 3.0;
    verify(
      vm::bbox3d{{-1408, 0, 0}, {1409, 673, 44}},
      16.0,
      ScalableCircle{3},
      vm::axis::x,
      false,
      profile,
      true);
  }

  SECTION("Onion low shallow box with spandrel")
  {
    const auto profile = makeArchPresetProfile(ArchPreset::OrientalOnion);
    verify(
      vm::bbox3d{{0, 0, 0}, {512, 64, 16}},
      16.0,
      EdgeAlignedCircle{96},
      vm::axis::y,
      true,
      profile,
      true);
  }

  SECTION("Adversarial wafer-thin huge onion emits no brush outside its box")
  {
    const auto profile = makeArchPresetProfile(ArchPreset::OrientalOnion);
    verify(
      vm::bbox3d{{-60001.8125, -65536, -65536}, {-59999.8125, -57233, -558}},
      16.0,
      ScalableCircle{2},
      vm::axis::z,
      true,
      profile,
      false);
  }

  SECTION("Carbon review regressions: pointedSegmental bulge, florentine envelope, wide flat horseshoe, and Shouldered+Keel/Ogee")
  {
    // pointedSegmentalHalf extreme sharpness/flatness stays strictly inside box
    for (const auto [sharp, flat] :
         std::vector<std::pair<double, double>>{{0.5, 100.0}, {0.6, 90.0}, {0.75, 80.0}})
    {
      auto profile = makeArchPresetProfile(ArchPreset::GothicPointed);
      profile.sharpness = sharp;
      profile.flatness = flat;
      const auto box = vm::bbox2d{{0, 0}, {256, 256}};
      const auto pieces = makeArchShapePieces(box, 16.0, 24, true, profile);
      REQUIRE(!pieces.arch.empty());
      checkPieces(pieces, box);
      verify(
        vm::bbox3d{{0, -32, 0}, {256, 32, 256}},
        16.0,
        EdgeAlignedCircle{16},
        vm::axis::y,
        true,
        profile,
        true);
    }

    // Florentine outer envelope on wide-haunch curves (Basket, Tudor, Shouldered) and thin wide Round
    for (const auto preset : {ArchPreset::RoundPseudoThreeCentered, ArchPreset::GothicTudor, ArchPreset::RoundShouldered})
    {
      auto profile = makeArchPresetProfile(preset);
      profile.florentine = 60.0;
      const auto box = vm::bbox2d{{0, 0}, {128, 128}};
      const auto pieces = makeArchShapePieces(box, 16.0, 24, true, profile);
      REQUIRE(!pieces.arch.empty());
      checkPieces(pieces, box);
    }
    {
      auto basketFl = ArchProfile{};
      basketFl.baseCurve = ArchBaseCurve::Basket;
      basketFl.flatness = 25.0;
      basketFl.florentine = 60.0;
      const auto box = vm::bbox2d{{0, 0}, {128, 128}};
      const auto pieces = makeArchShapePieces(box, 16.0, 24, true, basketFl);
      REQUIRE(!pieces.arch.empty());
      checkPieces(pieces, box);
    }
    {
      auto thinFl = ArchProfile{};
      thinFl.baseCurve = ArchBaseCurve::Round;
      thinFl.florentine = 100.0;
      const auto box = vm::bbox2d{{0, 0}, {1024, 128}};
      const auto pieces = makeArchShapePieces(box, 1.0, 24, false, thinFl);
      REQUIRE(!pieces.arch.empty());
      checkPieces(pieces, box);
    }

    // Wide flat 512x48 horseshoe & keyhole boxes stay disjoint and inside box
    {
      auto hs = makeArchPresetProfile(ArchPreset::ArabicRoundedHorseshoe);
      hs.closing = 60.0;
      const auto box = vm::bbox2d{{0, 0}, {512, 48}};
      const auto pieces = makeArchShapePieces(box, 16.0, 24, true, hs);
      REQUIRE(!pieces.arch.empty());
      checkPieces(pieces, box);
    }
    {
      auto kh = makeArchPresetProfile(ArchPreset::ArabicKeyhole);
      kh.closing = 45.0;
      const auto box = vm::bbox2d{{0, 0}, {512, 48}};
      const auto pieces = makeArchShapePieces(box, 28.0, 24, true, kh);
      REQUIRE(!pieces.arch.empty());
      checkPieces(pieces, box);
    }

    // Shouldered + Keel alters geometry rather than being overwritten by flat shoulder path
    {
      const auto box = vm::bbox2d{{0, 0}, {256, 256}};
      const auto baseShouldered = makeArchPresetProfile(ArchPreset::RoundShouldered);
      auto shoulderedKeel = baseShouldered;
      shoulderedKeel.keel = 65.0;
      const auto basePieces = makeArchShapePieces(box, 16.0, 24, false, baseShouldered);
      const auto keelPieces = makeArchShapePieces(box, 16.0, 24, false, shoulderedKeel);
      REQUIRE(!keelPieces.arch.empty());
      checkPieces(keelPieces, box);
      CHECK(basePieces.arch != keelPieces.arch);
    }
  }
}

} // namespace tb::mdl

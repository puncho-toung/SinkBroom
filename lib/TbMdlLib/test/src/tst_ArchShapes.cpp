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

// Clips a convex polygon by the half-plane left of a->b.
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
      // convex: no right turn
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

// Builds the brushes and checks them in 3D: closed, convex, inside the bounds, no short
// edges and, if asked, no two overlapping.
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
        // Each brush rounds its own planes, so two brushes that share a long face can
        // still intersect in a layer about 1e-5 thick; a real overlap is much thicker.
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

const auto StyledShapes = std::vector<ArchShape>{
  ArchShape::Horseshoe,
  ArchShape::PointedHorseshoe,
  ArchShape::Multifoil,
  ArchShape::Pointed,
  ArchShape::Ogee,
  ArchShape::Tudor,
  ArchShape::Trefoil,
  ArchShape::Onion,
  ArchShape::Cusped,
  ArchShape::MoonGate,
  ArchShape::FlaredLintel,
};

// Several settings per shape: the defaults, then each control at both ends of its range.
std::vector<ArchProfile> profileVariants(const ArchShape shape)
{
  auto base = ArchProfile{};
  base.shape = shape;

  auto result = std::vector<ArchProfile>{base};
  const auto add = [&](auto setter) {
    auto p = base;
    setter(p);
    result.push_back(p);
  };

  switch (shape)
  {
  case ArchShape::Horseshoe:
    add([](auto& p) { p.closing = 0.0; });
    add([](auto& p) { p.closing = 60.0; });
    break;
  case ArchShape::PointedHorseshoe:
    add([](auto& p) {
      p.closing = 60.0;
      p.sharpness = 4.0;
    });
    add([](auto& p) {
      p.closing = 0.0;
      p.sharpness = 0.55;
    });
    add([](auto& p) {
      p.closing = 60.0;
      p.sharpness = 0.55;
    });
    break;
  case ArchShape::Multifoil:
    add([](auto& p) { p.lobes = 3; });
    add([](auto& p) { p.lobes = 15; });
    break;
  case ArchShape::Pointed:
    add([](auto& p) { p.sharpness = 0.55; });
    add([](auto& p) { p.sharpness = 0.75; });
    add([](auto& p) { p.sharpness = 4.0; });
    break;
  case ArchShape::Ogee:
    add([](auto& p) {
      p.ogeeBulge = 20.0;
      p.tipHeight = 10.0;
    });
    add([](auto& p) {
      p.ogeeBulge = 90.0;
      p.tipHeight = 90.0;
    });
    add([](auto& p) {
      p.ogeeBulge = 90.0;
      p.tipHeight = 10.0;
    });
    break;
  case ArchShape::Tudor:
    add([](auto& p) { p.tudorFlatness = 0.0; });
    add([](auto& p) { p.tudorFlatness = 100.0; });
    break;
  case ArchShape::Trefoil:
    add([](auto& p) { p.lobeSize = 10.0; });
    add([](auto& p) { p.lobeSize = 100.0; });
    break;
  case ArchShape::Onion:
    add([](auto& p) {
      p.onionBulge = 0.0;
      p.tipHeight = 10.0;
    });
    add([](auto& p) {
      p.onionBulge = 60.0;
      p.tipHeight = 90.0;
    });
    break;
  case ArchShape::Cusped:
    add([](auto& p) {
      p.cusps = 2;
      p.cuspDepth = 100.0;
    });
    add([](auto& p) {
      p.cusps = 24;
      p.cuspDepth = 10.0;
    });
    add([](auto& p) {
      p.cusps = 24;
      p.cuspDepth = 100.0;
    });
    break;
  case ArchShape::MoonGate:
    add([](auto& p) { p.sillHeight = 0.0; });
    add([](auto& p) { p.sillHeight = 1024.0; });
    break;
  case ArchShape::FlaredLintel:
    add([](auto& p) { p.flareHeight = 0.0; });
    add([](auto& p) {
      p.beamDepth = 1.0;
      p.flareHeight = 1024.0;
      p.flareLength = 1.0;
    });
    add([](auto& p) {
      p.beamDepth = 1024.0;
      p.flareLength = 1024.0;
    });
    add([](auto& p) {
      p.beamDepth = 4.0;
      p.flareHeight = 200.0;
      p.flareLength = 30.0;
    });
    break;
  case ArchShape::Round:
    break;
  }
  return result;
}

} // namespace

TEST_CASE("ArchShapes.styleAndShapeLists")
{
  CHECK(archShapes(ArchStyle::Round) == std::vector<ArchShape>{ArchShape::Round});
  CHECK(
    archShapes(ArchStyle::Arabic)
    == std::vector<ArchShape>{
      ArchShape::Horseshoe, ArchShape::PointedHorseshoe, ArchShape::Multifoil});
  CHECK(
    archShapes(ArchStyle::Gothic)
    == std::vector<ArchShape>{
      ArchShape::Pointed, ArchShape::Ogee, ArchShape::Tudor, ArchShape::Trefoil});
  CHECK(
    archShapes(ArchStyle::Oriental)
    == std::vector<ArchShape>{
      ArchShape::Onion, ArchShape::Cusped, ArchShape::MoonGate, ArchShape::FlaredLintel});

  for (const auto style :
       {ArchStyle::Round, ArchStyle::Arabic, ArchStyle::Gothic, ArchStyle::Oriental})
  {
    for (const auto shape : archShapes(style))
    {
      CHECK(archStyle(shape) == style);
    }
  }

  CHECK(archShapeUsesSpandrel(ArchShape::MoonGate));
  CHECK_FALSE(archShapeUsesSpandrel(ArchShape::FlaredLintel));
  CHECK_FALSE(archShapeUsesThickness(ArchShape::FlaredLintel));

  CHECK(archSegmentsPerTurn(EdgeAlignedCircle{8}) == 8u);
  CHECK(archSegmentsPerTurn(VertexAlignedCircle{24}) == 24u);
  CHECK(archSegmentsPerTurn(ScalableCircle{2}) == 48u);
}

TEST_CASE("ArchShapes.roundIsNotBuiltHere")
{
  auto profile = ArchProfile{};
  const auto pieces =
    makeArchShapePieces(vm::bbox2d{{0, 0}, {128, 64}}, 16.0, 8, true, profile);
  CHECK(pieces.arch.empty());
  CHECK(pieces.spandrel.empty());
}

TEST_CASE("ArchShapes.piecesAreCleanAndDisjoint")
{
  const auto boxes = std::vector<vm::bbox2d>{
    {{-16, 0}, {16, 32}},      // small
    {{-512, -64}, {512, 704}}, // large
    {{-256, 0}, {256, 64}},    // flat
    {{-32, 0}, {32, 512}},     // tall
    {{0, 16}, {256, 176}},     // non-square, off the origin
    {{-3, 0}, {3, 4}},         // tiny
  };
  const auto thicknesses = std::vector<double>{1.0, 16.0, 64.0};
  const auto sideCounts = std::vector<size_t>{3, 8, 24, 96};

  for (const auto shape : StyledShapes)
  {
    for (const auto& profile : profileVariants(shape))
    {
      for (const auto& box : boxes)
      {
        for (const auto thickness : thicknesses)
        {
          for (const auto sides : sideCounts)
          {
            for (const auto spandrel : {false, true})
            {
              CAPTURE(
                int(shape),
                box,
                thickness,
                sides,
                spandrel,
                profile.closing,
                profile.sharpness,
                profile.lobes,
                profile.ogeeBulge,
                profile.tipHeight,
                profile.tudorFlatness,
                profile.lobeSize,
                profile.onionBulge,
                profile.cusps,
                profile.cuspDepth,
                profile.sillHeight,
                profile.beamDepth,
                profile.flareHeight,
                profile.flareLength);

              const auto pieces =
                makeArchShapePieces(box, thickness, sides, spandrel, profile);
              const auto total = checkPieces(pieces, box);

              if (box.size().x() >= 32.0)
              {
                CHECK(!pieces.arch.empty());
              }
              if (spandrel && archShapeUsesSpandrel(shape) && box.size().x() >= 32.0)
              {
                CHECK(!pieces.spandrel.empty());
              }
              if (!archShapeUsesSpandrel(shape))
              {
                CHECK(pieces.spandrel.empty());
              }
              // With the spandrel the pieces fill the box except for the opening.
              if (spandrel && shape != ArchShape::FlaredLintel && box.size().x() >= 32.0)
              {
                CHECK(total > 0.1 * box.volume());
              }
            }
          }
        }
      }
    }
  }
}

TEST_CASE("ArchShapes.spandrelFillsTheBoxAroundASolidArch")
{
  // A band thick enough to close the opening: arch and spandrel then fill the box.
  const auto box = vm::bbox2d{{0, 0}, {256, 128}};
  for (const auto shape : StyledShapes)
  {
    if (shape == ArchShape::FlaredLintel)
    {
      continue;
    }
    CAPTURE(int(shape));
    auto profile = ArchProfile{};
    profile.shape = shape;
    const auto pieces = makeArchShapePieces(box, 1024.0, 24, true, profile);
    const auto total = checkPieces(pieces, box);
    // Up to a few slivers left out along the top of the box.
    CHECK(total >= box.volume() * 0.99);
    CHECK(total <= box.volume() + 1e-3);
  }
}

TEST_CASE("ArchShapes.brushesAreCleanAndDisjoint")
{
  const auto bounds = std::vector<std::pair<vm::bbox3d, vm::axis::type>>{
    {vm::bbox3d{{-128, -32, 0}, {128, 32, 192}}, vm::axis::y},
    {vm::bbox3d{{-16, -64, 0}, {16, 64, 96}}, vm::axis::x},
    {vm::bbox3d{{-64, -48, -8}, {64, 48, 8}}, vm::axis::z},
    {vm::bbox3d{{0, 0, 0}, {512, 16, 64}}, vm::axis::y},
  };
  const auto circles = std::vector<CircleShape>{
    EdgeAlignedCircle{8}, VertexAlignedCircle{16}, ScalableCircle{1}};

  for (const auto shape : StyledShapes)
  {
    for (const auto& profile : profileVariants(shape))
    {
      for (const auto& [box, axis] : bounds)
      {
        for (const auto& circle : circles)
        {
          for (const auto spandrel : {false, true})
          {
            CAPTURE(int(shape), box, axis, spandrel);
            checkBrushes(box, 16.0, circle, axis, spandrel, profile, false);
          }
        }
      }
      // The full 3D overlap test is slow; run it once per setting.
      CAPTURE(int(shape));
      checkBrushes(
        bounds.front().first,
        16.0,
        EdgeAlignedCircle{12},
        bounds.front().second,
        true,
        profile,
        true);
    }
  }
}

TEST_CASE("ArchShapes.degenerateBoundsGiveNothing")
{
  for (const auto shape : StyledShapes)
  {
    auto profile = ArchProfile{};
    profile.shape = shape;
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

TEST_CASE("ArchShapes.shapesFitTheBox")
{
  // Every shape touches the bottom, both sides and the top of its box.
  const auto box = vm::bbox2d{{-100, 10}, {140, 210}};
  for (const auto shape : StyledShapes)
  {
    CAPTURE(int(shape));
    auto profile = ArchProfile{};
    profile.shape = shape;
    const auto pieces = makeArchShapePieces(box, 16.0, 24, false, profile);
    REQUIRE(!pieces.arch.empty());

    auto bounds = polygonBounds(pieces.arch.front());
    for (const auto& polygon : pieces.arch)
    {
      bounds = merge(bounds, polygonBounds(polygon));
    }
    CHECK(std::abs(bounds.min.x() - box.min.x()) < 1e-6);
    CHECK(std::abs(bounds.max.x() - box.max.x()) < 1e-6);
    CHECK(std::abs(bounds.max.y() - box.max.y()) < 1e-6);
    if (shape != ArchShape::FlaredLintel)
    {
      CHECK(std::abs(bounds.min.y() - box.min.y()) < 1e-6);
    }
  }
}

TEST_CASE("ArchShapes.flaredLintelEdgeCases")
{
  const auto box = vm::bbox2d{{0, 0}, {128, 64}};

  SECTION("sub-MinEdge middle span snaps cleanly without leaving a center gap")
  {
    auto profile = ArchProfile{};
    profile.shape = ArchShape::FlaredLintel;
    profile.beamDepth = 16.0;
    profile.flareHeight = 16.0;
    profile.flareLength = 63.80;

    const auto pieces = makeArchShapePieces(box, 16.0, 24, false, profile);
    CHECK(pieces.dropped == 0u);
    const auto total = checkPieces(pieces, box);
    CHECK(std::abs(total - box.size().x() * profile.beamDepth) < 1e-6);
  }

  SECTION("thin beam bounds flare slope so outer segments reach box corners")
  {
    auto profile = ArchProfile{};
    profile.shape = ArchShape::FlaredLintel;
    profile.beamDepth = 1.0;
    profile.flareHeight = 32.0;
    profile.flareLength = 16.0;

    const auto pieces = makeArchShapePieces(box, 16.0, 32, false, profile);
    CHECK(pieces.dropped == 0u);
    REQUIRE(!pieces.arch.empty());
    const auto total = checkPieces(pieces, box);
    CHECK(std::abs(total - box.size().x() * profile.beamDepth) < 1e-6);

    auto bounds = polygonBounds(pieces.arch.front());
    for (const auto& polygon : pieces.arch)
    {
      bounds = merge(bounds, polygonBounds(polygon));
    }
    CHECK(std::abs(bounds.min.x() - box.min.x()) < 1e-6);
    CHECK(std::abs(bounds.max.x() - box.max.x()) < 1e-6);
    CHECK(std::abs(bounds.max.y() - box.max.y()) < 1e-6);
  }
}

TEST_CASE("ArchShapes.moonGateSpandrelSealsAtHighSideCounts")
{
  const auto box = vm::bbox2d{{0, 0}, {256, 256}};
  auto profile = ArchProfile{};
  profile.shape = ArchShape::MoonGate;

  for (const auto sides : {size_t{48}, size_t{95}, size_t{96}})
  {
    CAPTURE(sides);
    const auto pieces = makeArchShapePieces(box, 1024.0, sides, true, profile);
    CHECK(pieces.dropped == 0u);
    const auto total = checkPieces(pieces, box);
    CHECK(std::abs(total - box.volume()) < 1e-3);
  }
}

TEST_CASE("ArchShapes.lowOnionSpandrelDoesNotOverlapArch")
{
  auto profile = ArchProfile{};
  profile.shape = ArchShape::Onion;
  profile.onionBulge = 60.0;
  profile.tipHeight = 90.0;

  for (const auto height : {8.0, 16.0})
  {
    CAPTURE(height);
    const auto box2d = vm::bbox2d{{0, 0}, {512, height}};
    const auto pieces = makeArchShapePieces(box2d, 16.0, 96, true, profile);
    checkPieces(pieces, box2d);

    const auto box3d = vm::bbox3d{{0, 0, 0}, {512, 64, height}};
    checkBrushes(box3d, 16.0, EdgeAlignedCircle{96}, vm::axis::y, true, profile, true);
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

  auto tudor0 = ArchProfile{};
  tudor0.shape = ArchShape::Tudor;
  tudor0.tudorFlatness = 0.0;

  auto tudor50 = tudor0;
  tudor50.tudorFlatness = 50.0;

  auto tudor100 = tudor0;
  tudor100.tudorFlatness = 100.0;

  auto pointed = ArchProfile{};
  pointed.shape = ArchShape::Pointed;
  pointed.sharpness = 1.0;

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
                        const bool expectNonEmpty,
                        const bool checkAllVertices = false) {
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
      if (checkAllVertices)
      {
        CHECK(brush.value().vertexCount() == p.size());
      }
      CHECK(bounds.expand(1e-4).contains(brush.value().bounds()));
      for (const auto* edge : brush.value().edges())
      {
        CHECK(vm::length(edge->vector()) >= 0.5 - 1e-4);
      }
      for (const auto& face : brush.value().faces())
      {
        for (const auto& v : brush.value().vertexPositions())
        {
          CHECK(face.boundary().point_status(v, 1e-4) != vm::plane_status::above);
        }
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
    auto profile = ArchProfile{};
    profile.shape = ArchShape::Pointed;
    profile.sharpness = 3.93;
    verify(
      vm::bbox3d{{-1408, 0, 0}, {1409, 673, 44}},
      16.0,
      ScalableCircle{3},
      vm::axis::x,
      false,
      profile,
      true);
  }

  SECTION("Pointed horseshoe high sharpness deep tunnel")
  {
    auto profile = ArchProfile{};
    profile.shape = ArchShape::PointedHorseshoe;
    profile.closing = 25.0;
    profile.sharpness = 4.0;
    verify(
      vm::bbox3d{{-153.875, 0, -192}, {3942.125, 64, 192}},
      16.0,
      EdgeAlignedCircle{72},
      vm::axis::x,
      false,
      profile,
      true);
  }

  SECTION("Pointed horseshoe narrow span off origin")
  {
    auto profile = ArchProfile{};
    profile.shape = ArchShape::PointedHorseshoe;
    profile.closing = 37.0;
    profile.sharpness = 1.89;
    verify(
      vm::bbox3d{{0, -60011, -16}, {2048, -59995, 16}},
      31.01,
      EdgeAlignedCircle{75},
      vm::axis::x,
      true,
      profile,
      true);
  }

  SECTION("Ogee high bulge low tip off origin")
  {
    auto profile = ArchProfile{};
    profile.shape = ArchShape::Ogee;
    profile.ogeeBulge = 90.0;
    profile.tipHeight = 10.0;
    verify(
      vm::bbox3d{{57792, -21656.5, -60255}, {60807, -21528.5, -59871}},
      57.76,
      ScalableCircle{3},
      vm::axis::x,
      true,
      profile,
      true);
  }

  SECTION("Pointed solid arch 8192 deep")
  {
    auto profile = ArchProfile{};
    profile.shape = ArchShape::Pointed;
    profile.sharpness = 3.78;
    verify(
      vm::bbox3d{{27035.5, -64, 59900}, {35227.5, 64, 60028}},
      127.25,
      VertexAlignedCircle{96},
      vm::axis::x,
      true,
      profile,
      true);
  }

  SECTION("Adversarial wafer-thin huge onion emits no brush outside its box")
  {
    auto profile = ArchProfile{};
    profile.shape = ArchShape::Onion;
    profile.onionBulge = 0.0;
    profile.tipHeight = 90.0;
    verify(
      vm::bbox3d{{-60001.8125, -65536, -65536}, {-59999.8125, -57233, -558}},
      16.0,
      ScalableCircle{2},
      vm::axis::z,
      true,
      profile,
      false);
  }

  SECTION("High-sided solid pointed wide shallow arch keeps all vertices")
  {
    auto profile = ArchProfile{};
    profile.shape = ArchShape::Pointed;
    profile.sharpness = 1.44;
    verify(
      vm::bbox3d{{0, 0, 0}, {24, 2048, 344}},
      667.18,
      EdgeAlignedCircle{95},
      vm::axis::x,
      true,
      profile,
      true,
      true);
  }

  SECTION("High-sided solid pointed wide arch keeps all vertices")
  {
    auto profile = ArchProfile{};
    profile.shape = ArchShape::Pointed;
    profile.sharpness = 1.33;
    verify(
      vm::bbox3d{{0, -4096, 0}, {96, 4096, 1024}},
      1024.0,
      EdgeAlignedCircle{96},
      vm::axis::x,
      false,
      profile,
      true,
      true);
  }
}

TEST_CASE("ArchShapes.pointedSpandrelTrimsShortTopEdgeInsteadOfDroppingPiece")
{
  auto profile = ArchProfile{};
  profile.shape = ArchShape::Pointed;
  profile.sharpness = 0.55;

  const auto box2d = vm::bbox2d{{0, 0}, {64, 128}};
  const auto pieces = makeArchShapePieces(box2d, 8.0, 96, true, profile);
  CHECK(pieces.dropped == 0u);
  // 96 pieces in all, as before the overlap repair (measured: 52 arch, 44 spandrel)
  CHECK(pieces.arch.size() + pieces.spandrel.size() == 96u);

  const auto totalArea = checkPieces(pieces, box2d);
  auto spandrelArea = 0.0;
  for (const auto& polygon : pieces.spandrel)
  {
    spandrelArea += area(polygon);
  }
  CHECK(spandrelArea > 1890.0);
  CHECK(totalArea > 3750.0);

  const auto box3d = vm::bbox3d{{0, 0, 0}, {64, 64, 128}};
  const auto brushes =
    checkBrushes(box3d, 8.0, EdgeAlignedCircle{96}, vm::axis::y, true, profile, true);
  CHECK(brushes.size() == 96u);
}

TEST_CASE("ArchShapes.longFlaredLintelKeepsAllBrushes")
{
  auto profile = ArchProfile{};
  profile.shape = ArchShape::FlaredLintel;

  const auto worldBounds = vm::bbox3d{131072.0};
  const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};

  const auto buildAndCheck = [&](const vm::bbox3d& bounds) {
    auto dropped = size_t{0};
    const auto result = createArchShapeBrushes(
      builder,
      bounds,
      16.0,
      EdgeAlignedCircle{96},
      vm::axis::y,
      false,
      profile,
      "stone",
      &dropped);
    REQUIRE(result.is_success());
    CHECK(dropped == 0u);
    CHECK(result.value().size() == 48u);

    auto polyhedra = std::vector<Polyhedron3>{};
    for (const auto& brush : result.value())
    {
      CHECK(brush.closed());
      CHECK(brush.faceCount() == 6u);
      CHECK(brush.vertexCount() == 8u);
      CHECK(bounds.expand(1e-4).contains(brush.bounds()));
      for (const auto* edge : brush.edges())
      {
        CHECK(vm::length(edge->vector()) >= 0.5 - 1e-4);
      }
      for (const auto& face : brush.faces())
      {
        for (const auto& v : brush.vertexPositions())
        {
          CHECK(face.boundary().point_status(v, 1e-4) != vm::plane_status::above);
        }
      }
      polyhedra.emplace_back(brush.vertexPositions());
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

    return result.value().size();
  };

  const auto shortCount = buildAndCheck(vm::bbox3d{{-64, 0, 0}, {64, 64, 192}});
  const auto longCount = buildAndCheck(vm::bbox3d{{-64, -32768, 0}, {64, 32768, 192}});
  CHECK(shortCount == longCount);
}

} // namespace tb::mdl

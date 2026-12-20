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

#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushGeometry.h"
#include "mdl/CatchConfig.h"
#include "mdl/EdgeSweep.h"
#include "mdl/MapFormat.h"
#include "mdl/Polyhedron3.h"

#include "vm/bbox.h"
#include "vm/constants.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <utility>
#include <vector>

namespace tb::mdl
{
namespace
{

constexpr double Quarter = vm::Cd::half_pi();

std::vector<vm::vec3d> makeSquareFace(const double z = 64.0)
{
  return {
    vm::vec3d{0.0, 0.0, z},
    vm::vec3d{64.0, 0.0, z},
    vm::vec3d{64.0, 64.0, z},
    vm::vec3d{0.0, 64.0, z},
  };
}

std::vector<vm::vec3d> makeRegularPolygonFace(
  const int sides,
  const double radius,
  const double phaseRad = 0.0,
  const double z = 64.0)
{
  std::vector<vm::vec3d> pts;
  pts.reserve(static_cast<size_t>(sides));
  const double twoPi = vm::Cd::two_pi();
  for (int i = 0; i < sides; ++i)
  {
    const double angle = phaseRad + twoPi * static_cast<double>(i) / static_cast<double>(sides);
    pts.emplace_back(
      32.0 + radius * std::cos(angle), 32.0 + radius * std::sin(angle), z);
  }
  return pts;
}

std::vector<vm::vec3d> makeRegularOctagonFace(const double radius, const double z = 64.0)
{
  return makeRegularPolygonFace(8, radius, 0.0, z);
}

std::vector<vm::vec3d> makeChamferedSquareFace(const double z = 64.0)
{
  return {
    vm::vec3d{16.0, 0.0, z},
    vm::vec3d{48.0, 0.0, z},
    vm::vec3d{64.0, 16.0, z},
    vm::vec3d{64.0, 48.0, z},
    vm::vec3d{48.0, 64.0, z},
    vm::vec3d{16.0, 64.0, z},
    vm::vec3d{0.0, 48.0, z},
    vm::vec3d{0.0, 16.0, z},
  };
}

std::vector<vm::vec3d> makeRectFace(
  const double width, const double depth, const double z = 64.0)
{
  return {
    vm::vec3d{0.0, 0.0, z},
    vm::vec3d{width, 0.0, z},
    vm::vec3d{width, depth, z},
    vm::vec3d{0.0, depth, z},
  };
}

double polyhedronVolume(const Polyhedron3& poly)
{
  if (!poly.polyhedron() || !poly.closed())
  {
    return 0.0;
  }
  const vm::vec3d origin = poly.bounds().center();
  double signedSixVol = 0.0;
  for (const auto* face : poly.faces())
  {
    const auto verts = face->vertexPositions();
    if (verts.size() < 3u)
    {
      continue;
    }
    const vm::vec3d v0 = verts[0] - origin;
    for (size_t i = 1u; i + 1u < verts.size(); ++i)
    {
      const vm::vec3d v1 = verts[i] - origin;
      const vm::vec3d v2 = verts[i + 1u] - origin;
      signedSixVol += vm::dot(v0, vm::cross(v1, v2));
    }
  }
  return std::abs(signedSixVol) / 6.0;
}

std::vector<Brush> checkBrushesCleanAndDisjoint(
  const EdgeSweepResult& res, const double minEdgeLen = 0.5)
{
  const vm::bbox3d worldBounds{8192.0};
  const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};
  REQUIRE(!res.brushes.empty());

  std::vector<Brush> built;
  std::vector<Polyhedron3> polys;
  built.reserve(res.brushes.size());
  polys.reserve(res.brushes.size());

  for (const auto& pts : res.brushes)
  {
    auto brushRes = builder.createBrush(pts, "stone");
    REQUIRE(brushRes.is_success());
    auto brush = std::move(brushRes.value());
    CHECK(brush.closed());
    CHECK(brush.faceCount() >= 4u);
    for (const auto* edge : brush.edges())
    {
      CHECK(vm::length(edge->vector()) >= minEdgeLen - 1e-6);
    }
    polys.emplace_back(brush.vertexPositions());
    built.push_back(std::move(brush));
  }

  for (size_t i = 0u; i < polys.size(); ++i)
  {
    for (size_t j = i + 1u; j < polys.size(); ++j)
    {
      const auto inter = polys[i].intersect(polys[j]);
      // Each brush rounds its own planes: two neighbours that share a face exactly can
      // still intersect in a layer about 1e-5 thick (0.0094 on a 16-sided dome). A real
      // overlap is thousands of units (see the fable review's tables).
      CHECK(polyhedronVolume(inter) <= 0.05);
    }
  }

  return built;
}

double minBrushDihedralDegrees(const Brush& brush)
{
  double minRad = vm::Cd::pi();
  for (const auto* edge : brush.edges())
  {
    const vm::vec3d n1 = vm::normalize(edge->firstFace()->normal());
    const vm::vec3d n2 = vm::normalize(edge->secondFace()->normal());
    const double dihedral =
      vm::Cd::pi() - std::acos(std::clamp(vm::dot(n1, n2), -1.0, 1.0));
    minRad = std::min(minRad, dihedral);
  }
  return vm::to_degrees(minRad);
}

size_t totalBrushFaceCount(const std::vector<Brush>& brushes)
{
  size_t total = 0u;
  for (const auto& b : brushes)
  {
    total += b.faceCount();
  }
  return total;
}

void checkBrushesInsideFacePrism(
  const std::vector<Brush>& brushes,
  const std::vector<vm::vec3d>& face,
  const vm::vec3d& normal)
{
  const size_t m = face.size();
  vm::vec3d center{0.0, 0.0, 0.0};
  for (const auto& p : face)
  {
    center = center + p;
  }
  center = center / static_cast<double>(m);

  for (size_t i = 0u; i < m; ++i)
  {
    const vm::vec3d& p0 = face[i];
    const vm::vec3d& p1 = face[(i + 1u) % m];
    vm::vec3d outN = vm::normalize(vm::cross(vm::normalize(p1 - p0), normal));
    if (vm::dot(outN, center - p0) > 0.0)
    {
      outN = -outN;
    }
    for (const auto& brush : brushes)
    {
      for (const auto& v : brush.vertexPositions())
      {
        CHECK(vm::dot(v - p0, outN) <= 1e-3);
      }
    }
  }
}

bool containsPoint(
  const std::vector<vm::vec3d>& pts, const vm::vec3d& target, const double eps = 1e-6)
{
  return std::ranges::any_of(
    pts, [&](const auto& p) { return vm::is_equal(p, target, eps); });
}

bool isOnGrid(const vm::vec3d& p, const double gridSize, const double eps = 1e-9)
{
  const auto checkCoord = [&](const double v) {
    const double snapped = std::round(v / gridSize) * gridSize;
    return std::abs(v - snapped) <= eps;
  };
  return checkCoord(p.x()) && checkCoord(p.y()) && checkCoord(p.z());
}

void checkAllBrushesValid(const EdgeSweepResult& res)
{
  const vm::bbox3d worldBounds{8192.0};
  const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};
  REQUIRE(!res.brushes.empty());
  for (const auto& pts : res.brushes)
  {
    const auto brushRes = builder.createBrush(pts, "stone");
    REQUIRE(brushRes.is_success());
    CHECK(brushRes.value().closed());
    CHECK(brushRes.value().faceCount() >= 4u);
  }
}

} // namespace

TEST_CASE("EdgeSweep")
{
  SECTION("edgeSweepReach returns expected distance for Bend, Fold, and Dome")
  {
    const auto square = makeSquareFace();

    const auto bendInput = EdgeSweepInput{square, vm::vec3d{0, 0, 1}, {0u}, 0u};
    CHECK_THAT(edgeSweepReach(bendInput), Catch::Matchers::WithinAbs(64.0, 1e-9));

    const auto foldOpposite = EdgeSweepInput{square, vm::vec3d{0, 0, 1}, {0u, 2u}, 0u};
    CHECK_THAT(edgeSweepReach(foldOpposite), Catch::Matchers::WithinAbs(32.0, 1e-9));

    const auto foldAdjacent = EdgeSweepInput{square, vm::vec3d{0, 0, 1}, {0u, 1u}, 0u};
    CHECK_THAT(
      edgeSweepReach(foldAdjacent),
      Catch::Matchers::WithinAbs(16.0 * std::sqrt(2.0), 1e-9));

    const auto domeInput =
      EdgeSweepInput{square, vm::vec3d{0, 0, 1}, {0u, 1u, 2u, 3u}, 0u};
    CHECK_THAT(edgeSweepReach(domeInput), Catch::Matchers::WithinAbs(32.0, 1e-9));
  }

  SECTION("1. Bend edge 0 across 64 produces one quarter-cylinder brush")
  {
    const auto input = EdgeSweepInput{makeSquareFace(), vm::vec3d{0, 0, 1}, {0u}, 0u};
    const auto params = EdgeSweepParams{64.0, 0.0, 4, 0, 0.0};

    const auto res = sweepFaceEdges(input, params);
    REQUIRE(res.is_success());
    const auto& value = res.value();

    CHECK(value.kind == EdgeSweepKind::Bend);
    CHECK_THAT(value.angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(value.radius, Catch::Matchers::WithinAbs(64.0, 1e-9));
    CHECK_THAT(value.riser, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(value.innerRadius, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(value.straight, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(value.height, Catch::Matchers::WithinAbs(64.0, 1e-9));
    CHECK(value.dropped == 0u);
    REQUIRE(value.brushes.size() == 1u);

    double maxZ = 0.0;
    for (const auto& p : value.brushes.front())
    {
      maxZ = std::max(maxZ, p.z());
      const double dy = 64.0 - p.y();
      const double dz = p.z() - 64.0;
      const double distFromPivot = std::hypot(dy, dz);
      const bool onQuarterCylinder = std::abs(distFromPivot - 64.0) <= 1e-9;
      const bool onPivotLine = std::abs(dy) <= 1e-9 && std::abs(dz) <= 1e-9;
      const bool onFlatSide =
        (std::abs(p.x()) <= 1e-9 || std::abs(p.x() - 64.0) <= 1e-9)
        && (onQuarterCylinder || onPivotLine);
      CHECK((onQuarterCylinder || onPivotLine || onFlatSide));
    }
    CHECK_THAT(maxZ, Catch::Matchers::WithinAbs(128.0, 1e-9));
    checkAllBrushesValid(value);
  }

  SECTION("2. Bend across 96 adds separate 32-unit straight prism brush")
  {
    const auto input = EdgeSweepInput{makeSquareFace(), vm::vec3d{0, 0, 1}, {0u}, 0u};
    const auto params = EdgeSweepParams{96.0, 0.0, 4, 0, 0.0};

    const auto res = sweepFaceEdges(input, params);
    REQUIRE(res.is_success());
    const auto& value = res.value();

    CHECK(value.kind == EdgeSweepKind::Bend);
    CHECK_THAT(value.angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(value.radius, Catch::Matchers::WithinAbs(64.0, 1e-9));
    CHECK_THAT(value.straight, Catch::Matchers::WithinAbs(32.0, 1e-9));
    CHECK_THAT(value.height, Catch::Matchers::WithinAbs(64.0, 1e-9));
    REQUIRE(value.brushes.size() == 2u);

    double maxY = 0.0;
    for (const auto& brushPts : value.brushes)
    {
      for (const auto& p : brushPts)
      {
        maxY = std::max(maxY, p.y());
      }
    }
    CHECK_THAT(maxY, Catch::Matchers::WithinAbs(96.0, 1e-9));
    CHECK(containsPoint(value.brushes.back(), vm::vec3d{0.0, 96.0, 128.0}, 1e-9));
    CHECK(containsPoint(value.brushes.back(), vm::vec3d{64.0, 96.0, 128.0}, 1e-9));
    checkBrushesCleanAndDisjoint(value);
  }

  SECTION("3. Bend with lift exceeding radius adds vertical riser and optional straight run")
  {
    const auto input = EdgeSweepInput{makeSquareFace(), vm::vec3d{0, 0, 1}, {0u}, 0u};

    // across = 64, lift = 80 -> R = 64, riser = 16 (z: 64..80), curve cap (z: 80..144)
    const auto resRiser = sweepFaceEdges(input, EdgeSweepParams{64.0, 80.0, 4, 0, 0.0});
    REQUIRE(resRiser.is_success());
    const auto& rVal = resRiser.value();
    CHECK(rVal.kind == EdgeSweepKind::Bend);
    CHECK_THAT(rVal.radius, Catch::Matchers::WithinAbs(64.0, 1e-9));
    CHECK_THAT(rVal.riser, Catch::Matchers::WithinAbs(16.0, 1e-9));
    CHECK_THAT(rVal.innerRadius, Catch::Matchers::WithinAbs(16.0, 1e-9));
    CHECK_THAT(rVal.angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(rVal.straight, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(rVal.height, Catch::Matchers::WithinAbs(80.0, 1e-9));
    REQUIRE(rVal.brushes.size() == 2u);
    checkBrushesCleanAndDisjoint(rVal);

    // across = 96, lift = 80 -> riser + curve + 32u straight prism
    const auto resExtended =
      sweepFaceEdges(input, EdgeSweepParams{96.0, 80.0, 4, 0, 0.0});
    REQUIRE(resExtended.is_success());
    const auto& eVal = resExtended.value();
    CHECK_THAT(eVal.radius, Catch::Matchers::WithinAbs(64.0, 1e-9));
    CHECK_THAT(eVal.riser, Catch::Matchers::WithinAbs(16.0, 1e-9));
    CHECK_THAT(eVal.straight, Catch::Matchers::WithinAbs(32.0, 1e-9));
    CHECK_THAT(eVal.height, Catch::Matchers::WithinAbs(80.0, 1e-9));
    REQUIRE(eVal.brushes.size() == 3u);
    checkBrushesCleanAndDisjoint(eVal);
  }

  SECTION("4. Bend of a non-rectangular quad produces slices instead of one brush")
  {
    const std::vector<vm::vec3d> skewedQuad{
      vm::vec3d{0.0, 0.0, 64.0},
      vm::vec3d{64.0, 0.0, 64.0},
      vm::vec3d{64.0, 64.0, 64.0},
      vm::vec3d{0.0, 48.0, 64.0},
    };
    const auto input = EdgeSweepInput{skewedQuad, vm::vec3d{0, 0, 1}, {0u}, 0u};
    const double reach = edgeSweepReach(input);
    const auto res = sweepFaceEdges(input, EdgeSweepParams{reach, 0.0, 4, 0, 0.0});
    REQUIRE(res.is_success());
    const auto& value = res.value();

    CHECK(value.kind == EdgeSweepKind::Bend);
    CHECK(value.brushes.size() == 4u);
    checkAllBrushesValid(value);
  }

  SECTION("5. Bend with gridSize 8 snaps generated points and omits duplicate stations")
  {
    // Use an off-grid face at z = 65 so station 0 is unmistakably unsnapped.
    const auto offGridSquare = makeSquareFace(65.0);
    const auto input = EdgeSweepInput{offGridSquare, vm::vec3d{0, 0, 1}, {0u}, 0u};
    const auto res = sweepFaceEdges(input, EdgeSweepParams{80.0, 16.0, 16, 0, 8.0});
    REQUIRE(res.is_success());
    const auto& value = res.value();

    REQUIRE(!value.brushes.empty());
    // Station 0 points remain unsnapped on the first slice; all other points lie on grid 8.
    for (const auto& brushPts : value.brushes)
    {
      for (const auto& p : brushPts)
      {
        const bool isStation0 = containsPoint(offGridSquare, p, 1e-9);
        if (!isStation0)
        {
          CHECK(isOnGrid(p, 8.0));
        }
      }
    }
    // High step count on an 8-unit grid collapses identical stations instead of emitting
    // duplicate slices or degenerate brushes.
    CHECK(value.brushes.size() <= 16u);
    checkAllBrushesValid(value);
  }

  SECTION("6. Fold two opposite edges at half width builds two quarter-cylinder brushes")
  {
    const auto input =
      EdgeSweepInput{makeSquareFace(), vm::vec3d{0, 0, 1}, {0u, 2u}, 0u};
    const auto res = sweepFaceEdges(input, EdgeSweepParams{32.0, 0.0, 4, 0, 0.0});
    REQUIRE(res.is_success());
    const auto& value = res.value();

    CHECK(value.kind == EdgeSweepKind::Fold);
    CHECK_THAT(value.angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(value.height, Catch::Matchers::WithinAbs(32.0, 1e-9));
    REQUIRE(value.brushes.size() == 2u);

    for (const auto& brushPts : value.brushes)
    {
      // Both brushes must contain the upright plane corners over the midline y = 32.
      CHECK(containsPoint(brushPts, vm::vec3d{0.0, 32.0, 64.0}, 1e-9));
      CHECK(containsPoint(brushPts, vm::vec3d{64.0, 32.0, 64.0}, 1e-9));
      CHECK(containsPoint(brushPts, vm::vec3d{0.0, 32.0, 96.0}, 1e-9));
      CHECK(containsPoint(brushPts, vm::vec3d{64.0, 32.0, 96.0}, 1e-9));

      for (const auto& p : brushPts)
      {
        const double dy = p.y() - 32.0;
        const double dz = p.z() - 64.0;
        const double distFromMidline = std::hypot(dy, dz);
        const bool onArc = std::abs(distFromMidline - 32.0) <= 1e-9;
        const bool onMidline = std::abs(dy) <= 1e-9 && std::abs(dz) <= 1e-9;
        CHECK((onArc || onMidline));
      }
    }
    checkAllBrushesValid(value);
  }

  SECTION("7. Fold two adjacent edges folds about diagonal and responds to rollNotches")
  {
    const auto input =
      EdgeSweepInput{makeSquareFace(), vm::vec3d{0, 0, 1}, {0u, 1u}, 0u};
    const double reach = edgeSweepReach(input);

    // With steps = 1 at quarter turn, every point lies either on the face or in the
    // upright plane through the diagonal x + y = 64.
    const auto resSingle = sweepFaceEdges(input, EdgeSweepParams{reach, 0.0, 1, 0, 0.0});
    REQUIRE(resSingle.is_success());
    REQUIRE(resSingle.value().brushes.size() == 2u);
    for (const auto& brushPts : resSingle.value().brushes)
    {
      for (const auto& p : brushPts)
      {
        const bool onFace = std::abs(p.z() - 64.0) <= 1e-9;
        const bool onDiagonalPlane = std::abs(p.x() + p.y() - 64.0) <= 1e-9;
        CHECK((onFace || onDiagonalPlane));
      }
    }
    checkAllBrushesValid(resSingle.value());

    // With steps = 4 at quarter turn, both parts meet at the upright diagonal peak.
    const auto resQuarter =
      sweepFaceEdges(input, EdgeSweepParams{reach, 0.0, 4, 0, 0.0});
    REQUIRE(resQuarter.is_success());
    REQUIRE(resQuarter.value().brushes.size() == 2u);
    const vm::vec3d peak{32.0, 32.0, 64.0 + 32.0 * std::sqrt(2.0)};
    CHECK(containsPoint(resQuarter.value().brushes[0], peak, 1e-9));
    CHECK(containsPoint(resQuarter.value().brushes[1], peak, 1e-9));
    checkAllBrushesValid(resQuarter.value());

    // rollNotches = -1 from quarter turn rolls back by one slice (quarter * 3 / 4).
    const auto resRolled =
      sweepFaceEdges(input, EdgeSweepParams{reach, 0.0, 4, -1, 0.0});
    REQUIRE(resRolled.is_success());
    CHECK_THAT(resRolled.value().angle, Catch::Matchers::WithinAbs(Quarter * 0.75, 1e-9));
    checkAllBrushesValid(resRolled.value());
  }

  SECTION("8. Fold with lift 32 stretches height to rhoMax + 32 at quarter turn")
  {
    const auto input =
      EdgeSweepInput{makeSquareFace(), vm::vec3d{0, 0, 1}, {0u, 2u}, 0u};
    const auto res = sweepFaceEdges(input, EdgeSweepParams{32.0, 32.0, 4, 0, 0.0});
    REQUIRE(res.is_success());
    const auto& value = res.value();

    CHECK(value.kind == EdgeSweepKind::Fold);
    CHECK_THAT(value.angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(value.height, Catch::Matchers::WithinAbs(32.0 + 32.0, 1e-9));
    REQUIRE(value.brushes.size() == 2u);
    checkAllBrushesValid(value);
  }

  SECTION("9. Dome all four edges closes at peak and shares ribs between neighbours")
  {
    const auto input =
      EdgeSweepInput{makeSquareFace(), vm::vec3d{0, 0, 1}, {0u, 1u, 2u, 3u}, 0u};
    const auto resFull = sweepFaceEdges(input, EdgeSweepParams{32.0, 0.0, 4, 0, 0.0});
    REQUIRE(resFull.is_success());
    const auto& fullVal = resFull.value();

    CHECK(fullVal.kind == EdgeSweepKind::Dome);
    CHECK_THAT(fullVal.angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(fullVal.height, Catch::Matchers::WithinAbs(32.0, 1e-9));
    REQUIRE(fullVal.brushes.size() == 4u);

    const vm::vec3d peak{32.0, 32.0, 96.0};
    for (const auto& brushPts : fullVal.brushes)
    {
      CHECK(containsPoint(brushPts, peak, 1e-9));
    }

    // Neighbouring panels i and (i + 1) % 4 share the centroid, their common corner,
    // and all 4 intermediate/final rib points along that corner (6 points total).
    for (size_t i = 0u; i < 4u; ++i)
    {
      const auto& panelA = fullVal.brushes[i];
      const auto& panelB = fullVal.brushes[(i + 1u) % 4u];
      size_t sharedCount = 0u;
      for (const auto& p : panelA)
      {
        if (containsPoint(panelB, p, 1e-9))
        {
          ++sharedCount;
        }
      }
      CHECK(sharedCount == 6u);
    }
    checkAllBrushesValid(fullVal);

    // Negative rollNotches opens the dome so no brush reaches the peak.
    const auto resOpen = sweepFaceEdges(input, EdgeSweepParams{32.0, 0.0, 4, -1, 0.0});
    REQUIRE(resOpen.is_success());
    REQUIRE(resOpen.value().brushes.size() == 4u);
    for (const auto& brushPts : resOpen.value().brushes)
    {
      CHECK_FALSE(containsPoint(brushPts, peak, 1e-6));
    }
    checkAllBrushesValid(resOpen.value());
  }

  SECTION("10. Dome with three of four edges builds three brushes")
  {
    const auto input =
      EdgeSweepInput{makeSquareFace(), vm::vec3d{0, 0, 1}, {0u, 1u, 2u}, 0u};
    const auto res = sweepFaceEdges(input, EdgeSweepParams{32.0, 0.0, 4, 0, 0.0});
    REQUIRE(res.is_success());
    CHECK(res.value().kind == EdgeSweepKind::Dome);
    REQUIRE(res.value().brushes.size() == 3u);
    checkAllBrushesValid(res.value());
  }

  SECTION("11. Invalid inputs return errors")
  {
    const auto square = makeSquareFace();

    // Edge index out of range
    CHECK(sweepFaceEdges(
            EdgeSweepInput{square, vm::vec3d{0, 0, 1}, {4u}, 4u},
            EdgeSweepParams{32.0, 0.0, 4, 0, 0.0})
            .is_error());

    // Face with fewer than three points
    CHECK(sweepFaceEdges(
            EdgeSweepInput{
              {vm::vec3d{0, 0, 64}, vm::vec3d{64, 0, 64}},
              vm::vec3d{0, 0, 1},
              {0u},
              0u},
            EdgeSweepParams{32.0, 0.0, 4, 0, 0.0})
            .is_error());

    // No selected edges
    CHECK(sweepFaceEdges(
            EdgeSweepInput{square, vm::vec3d{0, 0, 1}, {}, 0u},
            EdgeSweepParams{32.0, 0.0, 4, 0, 0.0})
            .is_error());

    // Zero-length edge
    CHECK(sweepFaceEdges(
            EdgeSweepInput{
              {
                vm::vec3d{0, 0, 64},
                vm::vec3d{0, 0, 64},
                vm::vec3d{64, 64, 64},
                vm::vec3d{0, 64, 64},
              },
              vm::vec3d{0, 0, 1},
              {0u},
              0u},
            EdgeSweepParams{32.0, 0.0, 4, 0, 0.0})
            .is_error());
  }

  SECTION("12. Snapped Bend, Fold, and Dome stay disjoint and edge-clean on chamfered square, octagon, and 16-gon")
  {
    const auto chamfered = makeChamferedSquareFace(64.0);
    const auto octagon = makeRegularPolygonFace(8, 32.0, 0.0, 64.0);
    const auto octagonFlat = makeRegularPolygonFace(8, 32.0, Quarter / 4.0, 64.0);
    const auto hexadecagon = makeRegularPolygonFace(16, 32.0, 0.0, 64.0);

    const std::array<double, 4> grids{1.0, 8.0, 16.0, 32.0};
    const std::array<std::vector<vm::vec3d>, 3> faces{chamfered, octagon, hexadecagon};

    for (size_t faceIdx = 0u; faceIdx < faces.size(); ++faceIdx)
    {
      const auto& face = faces[faceIdx];
      const size_t n = face.size();
      std::vector<size_t> allEdges(n);
      std::iota(allEdges.begin(), allEdges.end(), size_t{0u});

      const auto bendInput = EdgeSweepInput{face, vm::vec3d{0, 0, 1}, {0u}, 0u};
      const double bendReach = edgeSweepReach(bendInput);

      const auto foldOppInput = EdgeSweepInput{face, vm::vec3d{0, 0, 1}, {0u, n / 2u}, 0u};
      const double foldOppReach = edgeSweepReach(foldOppInput);

      const auto foldAdjInput = EdgeSweepInput{face, vm::vec3d{0, 0, 1}, {0u, 1u}, 0u};
      const double foldAdjReach = edgeSweepReach(foldAdjInput);

      const auto domeInput = EdgeSweepInput{face, vm::vec3d{0, 0, 1}, allEdges, 0u};
      const double domeReach = edgeSweepReach(domeInput);

      for (const double g : grids)
      {
        // Bend at lift = 0
        const auto bendRes0 =
          sweepFaceEdges(bendInput, EdgeSweepParams{bendReach, 0.0, 4, 0, g});
        REQUIRE(bendRes0.is_success());
        const auto bendBrushes0 = checkBrushesCleanAndDisjoint(bendRes0.value());
        if (faceIdx == 0u && g == 1.0)
        {
          size_t totalFaces = 0u;
          for (const auto& b : bendBrushes0)
          {
            totalFaces += b.faceCount();
          }
          CHECK(totalFaces <= 40u);
        }

        // Bend at lift = 16
        const auto bendRes16 =
          sweepFaceEdges(bendInput, EdgeSweepParams{bendReach + 16.0, 16.0, 4, 0, g});
        REQUIRE(bendRes16.is_success());
        checkBrushesCleanAndDisjoint(bendRes16.value());

        // Fold opposite edges
        const auto foldOppRes =
          sweepFaceEdges(foldOppInput, EdgeSweepParams{foldOppReach, 0.0, 4, 0, g});
        REQUIRE(foldOppRes.is_success());
        const auto foldOppBrushes = checkBrushesCleanAndDisjoint(foldOppRes.value());
        checkBrushesInsideFacePrism(foldOppBrushes, face, vm::vec3d{0, 0, 1});

        // Fold adjacent edges
        const auto foldAdjRes =
          sweepFaceEdges(foldAdjInput, EdgeSweepParams{foldAdjReach, 0.0, 4, 0, g});
        REQUIRE(foldAdjRes.is_success());
        const auto foldAdjBrushes = checkBrushesCleanAndDisjoint(foldAdjRes.value());
        checkBrushesInsideFacePrism(foldAdjBrushes, face, vm::vec3d{0, 0, 1});

        // Dome all edges: no overlap and nothing outside the face outline
        const auto domeRes =
          sweepFaceEdges(domeInput, EdgeSweepParams{domeReach, 0.0, 4, 0, g});
        REQUIRE(domeRes.is_success());
        const auto domeBrushes = checkBrushesCleanAndDisjoint(domeRes.value());
        checkBrushesInsideFacePrism(domeBrushes, face, vm::vec3d{0, 0, 1});
      }
    }

    // Fable M3 micro-edge regression: regular octagon across 96, lift 64, grid 1, steps 4
    for (const auto& oct : {octagon, octagonFlat})
    {
      const auto input = EdgeSweepInput{oct, vm::vec3d{0, 0, 1}, {0u}, 0u};
      const auto res = sweepFaceEdges(input, EdgeSweepParams{96.0, 64.0, 4, 0, 1.0});
      REQUIRE(res.is_success());
      checkBrushesCleanAndDisjoint(res.value());
    }
  }

  SECTION("13. Rectangle 128x32 Fold stays inside face prism and Dome uses smallest edge distance")
  {
    const auto rect = makeRectFace(128.0, 32.0, 64.0);

    // Fold on unequal adjacent edges (bottom and right): must stay within [0,128] x [0,32]
    const auto foldInput = EdgeSweepInput{rect, vm::vec3d{0, 0, 1}, {0u, 1u}, 0u};
    const double foldReach = edgeSweepReach(foldInput);
    for (const double g : {0.0, 1.0, 8.0, 16.0, 32.0})
    {
      const auto res = sweepFaceEdges(foldInput, EdgeSweepParams{foldReach, 0.0, 4, 0, g});
      REQUIRE(res.is_success());
      const auto brushes = checkBrushesCleanAndDisjoint(res.value());
      checkBrushesInsideFacePrism(brushes, rect, vm::vec3d{0, 0, 1});
      for (const auto& b : brushes)
      {
        CHECK(b.bounds().min.x() >= -1e-3);
        CHECK(b.bounds().max.x() <= 128.0 + 1e-3);
        CHECK(b.bounds().min.y() >= -1e-3);
        CHECK(b.bounds().max.y() <= 32.0 + 1e-3);
      }
    }

    // Dome on 128x32 rectangle: smallest distance from centroid to edges is 16 (not mean 40)
    const auto domeInput = EdgeSweepInput{rect, vm::vec3d{0, 0, 1}, {0u, 1u, 2u, 3u}, 0u};
    const double domeReach = edgeSweepReach(domeInput);
    const auto domeUnsnapped =
      sweepFaceEdges(domeInput, EdgeSweepParams{domeReach, 0.0, 4, 0, 0.0});
    REQUIRE(domeUnsnapped.is_success());
    CHECK_THAT(domeUnsnapped.value().height, Catch::Matchers::WithinAbs(16.0, 1e-9));
    const auto domeUnsnappedBrushes = checkBrushesCleanAndDisjoint(domeUnsnapped.value());
    checkBrushesInsideFacePrism(domeUnsnappedBrushes, rect, vm::vec3d{0, 0, 1});

    for (const double g : {1.0, 8.0, 16.0})
    {
      const auto res = sweepFaceEdges(domeInput, EdgeSweepParams{domeReach, 0.0, 4, 0, g});
      REQUIRE(res.is_success());
      const auto brushes = checkBrushesCleanAndDisjoint(res.value());
      checkBrushesInsideFacePrism(brushes, rect, vm::vec3d{0, 0, 1});
    }
  }

  SECTION("14. Snapped straight extension reports built length, omits sub-grid run, and triangle Dome snaps peak")
  {
    // Diagonal diamond at grid 32: built straight run is 32*sqrt(2) (~45.25), matching result.straight
    const std::vector<vm::vec3d> diamond{
      vm::vec3d{32.0, 0.0, 64.0},
      vm::vec3d{64.0, 32.0, 64.0},
      vm::vec3d{32.0, 64.0, 64.0},
      vm::vec3d{0.0, 32.0, 64.0},
    };
    const auto diamondInput = EdgeSweepInput{diamond, vm::vec3d{0, 0, 1}, {0u}, 0u};
    const auto diamondRes =
      sweepFaceEdges(diamondInput, EdgeSweepParams{96.0, 0.0, 4, 0, 32.0});
    REQUIRE(diamondRes.is_success());
    const double expectedStraight = 32.0 * std::sqrt(2.0);
    CHECK_THAT(
      diamondRes.value().straight, Catch::Matchers::WithinAbs(expectedStraight, 1e-6));
    const auto diamondBrushes = checkBrushesCleanAndDisjoint(diamondRes.value());
    const vm::vec3d inwardA = vm::normalize(vm::vec3d{-1.0, 1.0, 0.0});
    const double w = edgeSweepReach(diamondInput);
    double maxAcross = 0.0;
    for (const auto& b : diamondBrushes)
    {
      for (const auto& p : b.vertexPositions())
      {
        maxAcross = std::max(maxAcross, vm::dot(p - diamond.front(), inwardA));
      }
    }
    CHECK_THAT(maxAcross - w, Catch::Matchers::WithinAbs(diamondRes.value().straight, 1e-6));

    // Sub-grid straight extension is omitted cleanly without incrementing dropped
    const auto squareInput = EdgeSweepInput{makeSquareFace(), vm::vec3d{0, 0, 1}, {0u}, 0u};
    const auto subGridRes =
      sweepFaceEdges(squareInput, EdgeSweepParams{69.0, 0.0, 4, 0, 16.0});
    REQUIRE(subGridRes.is_success());
    CHECK_THAT(subGridRes.value().straight, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK(subGridRes.value().dropped == 0u);
    checkBrushesCleanAndDisjoint(subGridRes.value());

    // Triangle Dome at grid 16: base center and peak snap onto grid 16 without overlap
    const std::vector<vm::vec3d> tri{
      vm::vec3d{0.0, 0.0, 64.0},
      vm::vec3d{64.0, 0.0, 64.0},
      vm::vec3d{0.0, 64.0, 64.0},
    };
    const auto triInput = EdgeSweepInput{tri, vm::vec3d{0, 0, 1}, {0u, 1u, 2u}, 0u};
    const double triReach = edgeSweepReach(triInput);
    const auto triRes =
      sweepFaceEdges(triInput, EdgeSweepParams{triReach, 0.0, 4, 0, 16.0});
    REQUIRE(triRes.is_success());
    CHECK_THAT(triRes.value().height, Catch::Matchers::WithinAbs(16.0, 1e-9));
    for (const auto& brushPts : triRes.value().brushes)
    {
      CHECK(containsPoint(brushPts, vm::vec3d{16.0, 16.0, 64.0}, 1e-6));
      CHECK(containsPoint(brushPts, vm::vec3d{16.0, 16.0, 80.0}, 1e-6));
    }
    const auto triBrushes = checkBrushesCleanAndDisjoint(triRes.value());
    checkBrushesInsideFacePrism(triBrushes, tri, vm::vec3d{0, 0, 1});
  }

  SECTION("15. Fix round 2: no straight sliver wedge, planar lifted side quads, dropped refused stations, and grid-snapped Dome")
  {
    // N1: non-rectangular 4-edged face (3 distinct pivot distances), across 64 and 80,
    // lift 0, steps 4, grids 16/32/64 must not emit a sliver wedge.
    const std::vector<vm::vec3d> skewedQuad{
      vm::vec3d{0.0, 0.0, 64.0},
      vm::vec3d{64.0, 0.0, 64.0},
      vm::vec3d{64.0, 64.0, 64.0},
      vm::vec3d{0.0, 48.0, 64.0},
    };
    const auto skewedInput = EdgeSweepInput{skewedQuad, vm::vec3d{0, 0, 1}, {0u}, 0u};
    for (const double g : {16.0, 32.0, 64.0})
    {
      const auto res = sweepFaceEdges(skewedInput, EdgeSweepParams{64.0, 0.0, 4, 0, g});
      REQUIRE(res.is_success());
      CHECK(res.value().kind == EdgeSweepKind::Bend);
      const auto brushes = checkBrushesCleanAndDisjoint(res.value());
      for (const auto& b : brushes)
      {
        CHECK(minBrushDihedralDegrees(b) >= 10.0);
      }
    }
    // Quarter-turn station stands square at the pivot; a straight run is a uniform
    // flat-sided prism rather than a tapered wedge.
    const auto skewedRunRes =
      sweepFaceEdges(skewedInput, EdgeSweepParams{80.0, 0.0, 4, 0, 16.0});
    REQUIRE(skewedRunRes.is_success());
    CHECK_THAT(skewedRunRes.value().straight, Catch::Matchers::WithinAbs(16.0, 1e-6));
    const auto skewedRunBrushes = checkBrushesCleanAndDisjoint(skewedRunRes.value());
    CHECK(minBrushDihedralDegrees(skewedRunBrushes.back()) >= 70.0);

    // M3 remainder: pinned hinge and planar station snapping keep Bend side quads planar
    // (riser = 6 faces, 4 curve slices x 6 faces = 24 faces, straight = 6 faces -> 36 faces).
    const auto skewedLift80Res =
      sweepFaceEdges(skewedInput, EdgeSweepParams{80.0, 80.0, 4, 0, 1.0});
    REQUIRE(skewedLift80Res.is_success());
    CHECK(skewedLift80Res.value().kind == EdgeSweepKind::Bend);
    const auto skewedLift80Brushes = checkBrushesCleanAndDisjoint(skewedLift80Res.value());
    CHECK(totalBrushFaceCount(skewedLift80Brushes) == 36u);

    const auto skewedLift96Res =
      sweepFaceEdges(skewedInput, EdgeSweepParams{64.0, 96.0, 4, 0, 1.0});
    REQUIRE(skewedLift96Res.is_success());
    CHECK(skewedLift96Res.value().kind == EdgeSweepKind::Bend);
    const auto skewedLift96Brushes = checkBrushesCleanAndDisjoint(skewedLift96Res.value());
    CHECK(totalBrushFaceCount(skewedLift96Brushes) == 30u);

    const auto hexBottom =
      makeRegularPolygonFace(16, 32.0, -Quarter - Quarter / 8.0, 64.0);

    // N4: Coarse-grid Bend on a diagonal triangle stays clean/disjoint, and Bend
    // stations refused by separation or collapse are counted in result.dropped.
    const std::vector<vm::vec3d> tri{
      vm::vec3d{0.0, 0.0, 64.0},
      vm::vec3d{64.0, 0.0, 64.0},
      vm::vec3d{0.0, 64.0, 64.0},
    };
    const auto triRefusedRes = sweepFaceEdges(
      EdgeSweepInput{tri, vm::vec3d{0, 0, 1}, {1u}, 1u},
      EdgeSweepParams{64.0, 64.0, 4, 0, 64.0});
    REQUIRE(triRefusedRes.is_success());
    if (!triRefusedRes.value().brushes.empty())
    {
      checkBrushesCleanAndDisjoint(triRefusedRes.value());
    }
    const auto triCoarseRefusedRes = sweepFaceEdges(
      EdgeSweepInput{tri, vm::vec3d{0, 0, 1}, {1u}, 1u},
      EdgeSweepParams{64.0, 64.0, 4, 0, 128.0});
    REQUIRE(triCoarseRefusedRes.is_success());
    CHECK(triCoarseRefusedRes.value().dropped > 0u);

    const auto narrowRect = makeRectFace(48.0, 16.0, 64.0);
    const auto narrowRefusedRes = sweepFaceEdges(
      EdgeSweepInput{narrowRect, vm::vec3d{0, 0, 1}, {0u}, 0u},
      EdgeSweepParams{64.0, 64.0, 4, 0, 64.0});
    REQUIRE(narrowRefusedRes.is_success());
    CHECK(narrowRefusedRes.value().dropped > 0u);

    // N5: Square Dome keeps per-point grid snapping (every vertex on grid 16); non-square
    // Dome snaps rings along ribs to grid heights without leaving rib planes or outline.
    const auto square = makeSquareFace(64.0);
    const auto squareDomeRes = sweepFaceEdges(
      EdgeSweepInput{square, vm::vec3d{0, 0, 1}, {0u, 1u, 2u, 3u}, 0u},
      EdgeSweepParams{32.0, 0.0, 4, 0, 16.0});
    REQUIRE(squareDomeRes.is_success());
    const auto squareDomeBrushes = checkBrushesCleanAndDisjoint(squareDomeRes.value());
    CHECK(squareDomeBrushes.size() == 4u);
    for (const auto& b : squareDomeBrushes)
    {
      for (const auto& p : b.vertexPositions())
      {
        CHECK(isOnGrid(p, 16.0));
      }
    }
    checkBrushesInsideFacePrism(squareDomeBrushes, square, vm::vec3d{0, 0, 1});

    std::vector<size_t> allHexEdges(16u);
    std::iota(allHexEdges.begin(), allHexEdges.end(), size_t{0u});
    const auto hexDomeInput =
      EdgeSweepInput{hexBottom, vm::vec3d{0, 0, 1}, allHexEdges, 0u};
    const double hexDomeReach = edgeSweepReach(hexDomeInput);
    const auto hexDomeRes =
      sweepFaceEdges(hexDomeInput, EdgeSweepParams{hexDomeReach, 0.0, 4, 0, 16.0});
    REQUIRE(hexDomeRes.is_success());
    const auto hexDomeBrushes = checkBrushesCleanAndDisjoint(hexDomeRes.value());
    checkBrushesInsideFacePrism(hexDomeBrushes, hexBottom, vm::vec3d{0, 0, 1});
    for (const auto& b : hexDomeBrushes)
    {
      size_t peakHeightCount = 0u;
      for (const auto& p : b.vertexPositions())
      {
        const double zSnapped = std::round(p.z() / 16.0) * 16.0;
        CHECK(std::abs(p.z() - zSnapped) <= 1e-6);
        if (std::abs(p.z() - 96.0) <= 1e-6)
        {
          ++peakHeightCount;
        }
      }
      // Rib-ring snapping closes cleanly at the peak without a flat z=96 cap ring.
      CHECK(peakHeightCount == 1u);
    }
  }

  SECTION("16. Round 3: many-edged faces always Dome, edgeSweepKind, panel invariance, and Bend rollNotches")
  {
    const auto octagon = makeRegularOctagonFace(32.0, 64.0);
    const auto octOne = EdgeSweepInput{octagon, vm::vec3d{0, 0, 1}, {1u}, 1u};
    const auto octTwoAdj = EdgeSweepInput{octagon, vm::vec3d{0, 0, 1}, {1u, 2u}, 1u};
    const auto octTwoOpp = EdgeSweepInput{octagon, vm::vec3d{0, 0, 1}, {1u, 5u}, 1u};
    const auto octThree = EdgeSweepInput{octagon, vm::vec3d{0, 0, 1}, {0u, 1u, 2u}, 1u};

    CHECK(edgeSweepKind(octOne) == EdgeSweepKind::Dome);
    CHECK(edgeSweepKind(octTwoAdj) == EdgeSweepKind::Dome);
    CHECK(edgeSweepKind(octTwoOpp) == EdgeSweepKind::Dome);
    CHECK(edgeSweepKind(octThree) == EdgeSweepKind::Dome);

    const double octReach = edgeSweepReach(octOne);
    CHECK_THAT(edgeSweepReach(octTwoAdj), Catch::Matchers::WithinAbs(octReach, 1e-9));
    CHECK_THAT(edgeSweepReach(octTwoOpp), Catch::Matchers::WithinAbs(octReach, 1e-9));
    CHECK_THAT(edgeSweepReach(octThree), Catch::Matchers::WithinAbs(octReach, 1e-9));

    const double smallAcross = octReach * (1.0 - std::cos(Quarter * 0.5));
    const std::array<std::pair<double, double>, 4> drags{{
      {smallAcross, 0.0},
      {octReach, 0.0},
      {octReach, 16.0},
      {smallAcross, 16.0},
    }};
    const std::array<double, 3> grids{0.0, 16.0, 32.0};

    const std::array<std::pair<EdgeSweepInput, size_t>, 3> octCases{{
      {octOne, 1u},
      {octTwoAdj, 2u},
      {octTwoOpp, 2u},
    }};

    for (const auto& [input, expectedBrushes] : octCases)
    {
      for (const auto& [across, lift] : drags)
      {
        for (const double g : grids)
        {
          const auto res = sweepFaceEdges(input, EdgeSweepParams{across, lift, 4, 0, g});
          REQUIRE(res.is_success());
          CHECK(res.value().kind == EdgeSweepKind::Dome);
          CHECK(res.value().brushes.size() == expectedBrushes);
          const auto brushes = checkBrushesCleanAndDisjoint(res.value());
          checkBrushesInsideFacePrism(brushes, octagon, vm::vec3d{0, 0, 1});
        }
      }
    }

    // One-edge panel on the regular octagon equals that same edge's panel in the
    // three-edge result (that edge and its two neighbours) with the same parameters.
    for (const auto& [across, lift] : drags)
    {
      for (const double g : grids)
      {
        const auto params = EdgeSweepParams{across, lift, 4, 0, g};
        const auto resOne = sweepFaceEdges(octOne, params);
        const auto resThree = sweepFaceEdges(octThree, params);
        REQUIRE(resOne.is_success());
        REQUIRE(resThree.is_success());
        REQUIRE(resOne.value().brushes.size() == 1u);
        REQUIRE(resThree.value().brushes.size() == 3u);

        const auto& ptsOne = resOne.value().brushes[0];
        const auto& ptsThreeMid = resThree.value().brushes[1];
        REQUIRE(ptsOne.size() == ptsThreeMid.size());
        for (size_t k = 0u; k < ptsOne.size(); ++k)
        {
          CHECK(vm::is_equal(ptsOne[k], ptsThreeMid[k], 1e-9));
        }
      }
    }

    // Irregular pentagon with 1 edge: Dome, clean and disjoint.
    const std::vector<vm::vec3d> irregularPentagon{
      vm::vec3d{0.0, 0.0, 64.0},
      vm::vec3d{72.0, 0.0, 64.0},
      vm::vec3d{80.0, 48.0, 64.0},
      vm::vec3d{36.0, 76.0, 64.0},
      vm::vec3d{-8.0, 40.0, 64.0},
    };
    const auto pentOne = EdgeSweepInput{irregularPentagon, vm::vec3d{0, 0, 1}, {0u}, 0u};
    CHECK(edgeSweepKind(pentOne) == EdgeSweepKind::Dome);
    const double pentReach = edgeSweepReach(pentOne);
    for (const double g : grids)
    {
      for (const double lift : {0.0, 16.0})
      {
        const auto res =
          sweepFaceEdges(pentOne, EdgeSweepParams{pentReach, lift, 4, 0, g});
        REQUIRE(res.is_success());
        CHECK(res.value().kind == EdgeSweepKind::Dome);
        CHECK(res.value().brushes.size() == 1u);
        const auto brushes = checkBrushesCleanAndDisjoint(res.value());
        checkBrushesInsideFacePrism(brushes, irregularPentagon, vm::vec3d{0, 0, 1});
      }
    }

    // 3- and 4-edged faces keep Bend (1 edge) and Fold (2 edges).
    const auto square = makeSquareFace(64.0);
    const auto sqBend = EdgeSweepInput{square, vm::vec3d{0, 0, 1}, {0u}, 0u};
    const auto sqFold = EdgeSweepInput{square, vm::vec3d{0, 0, 1}, {0u, 2u}, 0u};
    const std::vector<vm::vec3d> tri{
      vm::vec3d{0.0, 0.0, 64.0},
      vm::vec3d{64.0, 0.0, 64.0},
      vm::vec3d{0.0, 64.0, 64.0},
    };
    const auto triBend = EdgeSweepInput{tri, vm::vec3d{0, 0, 1}, {0u}, 0u};

    CHECK(edgeSweepKind(sqBend) == EdgeSweepKind::Bend);
    CHECK(edgeSweepKind(sqFold) == EdgeSweepKind::Fold);
    CHECK(edgeSweepKind(triBend) == EdgeSweepKind::Bend);

    const auto sqBendRes = sweepFaceEdges(sqBend, EdgeSweepParams{64.0, 0.0, 4, 0, 0.0});
    REQUIRE(sqBendRes.is_success());
    CHECK(sqBendRes.value().kind == EdgeSweepKind::Bend);
    checkBrushesCleanAndDisjoint(sqBendRes.value());

    const auto sqFoldRes = sweepFaceEdges(sqFold, EdgeSweepParams{32.0, 0.0, 4, 0, 0.0});
    REQUIRE(sqFoldRes.is_success());
    CHECK(sqFoldRes.value().kind == EdgeSweepKind::Fold);
    checkBrushesCleanAndDisjoint(sqFoldRes.value());

    const auto triBendRes = sweepFaceEdges(triBend, EdgeSweepParams{64.0, 0.0, 4, 0, 0.0});
    REQUIRE(triBendRes.is_success());
    CHECK(triBendRes.value().kind == EdgeSweepKind::Bend);
    checkBrushesCleanAndDisjoint(triBendRes.value());

    // Bend rollNotches at steps = 4: base Bend angle is Quarter (90 deg) for any across > 0;
    // negative notches roll back by Quarter/4 per notch, positive notches advance up to Pi (180 deg)
    // without creating a straight run when across <= w.
    const double sixteenthTurn = Quarter / 4.0;
    const auto bendNotch0 =
      sweepFaceEdges(sqBend, EdgeSweepParams{32.0, 0.0, 4, 0, 0.0});
    const auto bendNotchMinus1 =
      sweepFaceEdges(sqBend, EdgeSweepParams{32.0, 0.0, 4, -1, 0.0});
    const auto bendNotchMinus2 =
      sweepFaceEdges(sqBend, EdgeSweepParams{32.0, 0.0, 4, -2, 0.0});
    const auto bendNotchMinus4 =
      sweepFaceEdges(sqBend, EdgeSweepParams{32.0, 0.0, 4, -4, 0.0});
    const auto bendNotchPlus2 =
      sweepFaceEdges(sqBend, EdgeSweepParams{32.0, 0.0, 4, 2, 0.0});
    const auto bendNotchPlus6 =
      sweepFaceEdges(sqBend, EdgeSweepParams{32.0, 0.0, 4, 6, 0.0});
    REQUIRE(bendNotch0.is_success());
    REQUIRE(bendNotchMinus1.is_success());
    REQUIRE(bendNotchMinus2.is_success());
    REQUIRE(bendNotchMinus4.is_success());
    REQUIRE(bendNotchPlus2.is_success());
    REQUIRE(bendNotchPlus6.is_success());

    CHECK_THAT(bendNotch0.value().angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(
      bendNotchMinus1.value().angle, Catch::Matchers::WithinAbs(3.0 * sixteenthTurn, 1e-9));
    CHECK_THAT(
      bendNotchMinus2.value().angle, Catch::Matchers::WithinAbs(2.0 * sixteenthTurn, 1e-9));
    CHECK_THAT(bendNotchMinus4.value().angle, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK(bendNotchMinus4.value().brushes.empty());
    CHECK_THAT(
      bendNotchPlus2.value().angle, Catch::Matchers::WithinAbs(6.0 * sixteenthTurn, 1e-9));
    CHECK_THAT(bendNotchPlus2.value().straight, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(bendNotchPlus2.value().riser, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(
      bendNotchPlus6.value().angle, Catch::Matchers::WithinAbs(vm::Cd::pi(), 1e-9));
    checkBrushesCleanAndDisjoint(bendNotch0.value());
    checkBrushesCleanAndDisjoint(bendNotchMinus1.value());
    checkBrushesCleanAndDisjoint(bendNotchMinus2.value());
    checkBrushesCleanAndDisjoint(bendNotchPlus2.value());
    checkBrushesCleanAndDisjoint(bendNotchPlus6.value());
  }

  SECTION("17. Single-edge Bend pulls up only active strip [0..across] on a 128u face")
  {
    const auto bigFace = makeRectFace(128.0, 128.0, 64.0);
    const auto input = EdgeSweepInput{bigFace, vm::vec3d{0, 0, 1}, {0u}, 0u};

    const auto res = sweepFaceEdges(input, EdgeSweepParams{32.0, 0.0, 4, 0, 0.0});
    REQUIRE(res.is_success());
    const auto& value = res.value();
    CHECK(value.kind == EdgeSweepKind::Bend);
    CHECK_THAT(value.angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(value.radius, Catch::Matchers::WithinAbs(32.0, 1e-9));
    CHECK_THAT(value.riser, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(value.straight, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(value.height, Catch::Matchers::WithinAbs(32.0, 1e-9));
    REQUIRE(value.brushes.size() == 1u);

    const auto brushes = checkBrushesCleanAndDisjoint(value);
    double minY = std::numeric_limits<double>::max();
    double maxY = std::numeric_limits<double>::lowest();
    double maxZ = std::numeric_limits<double>::lowest();
    for (const auto& b : brushes)
    {
      for (const auto& p : b.vertexPositions())
      {
        minY = std::min(minY, p.y());
        maxY = std::max(maxY, p.y());
        maxZ = std::max(maxZ, p.z());
      }
    }
    CHECK(minY >= -1e-6);
    CHECK(maxY <= 32.0 + 1e-6);
    CHECK_THAT(maxZ, Catch::Matchers::WithinAbs(96.0, 1e-6));
  }

  SECTION("18. Single-edge Bend ogival buttress: across = 32, lift = 96 on 128u face")
  {
    const auto bigFace = makeRectFace(128.0, 128.0, 64.0);
    const auto input = EdgeSweepInput{bigFace, vm::vec3d{0, 0, 1}, {0u}, 0u};

    const auto res = sweepFaceEdges(input, EdgeSweepParams{32.0, 96.0, 4, 0, 0.0});
    REQUIRE(res.is_success());
    const auto& value = res.value();
    CHECK(value.kind == EdgeSweepKind::Bend);
    CHECK_THAT(value.angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(value.radius, Catch::Matchers::WithinAbs(32.0, 1e-9));
    CHECK_THAT(value.riser, Catch::Matchers::WithinAbs(64.0, 1e-9));
    CHECK_THAT(value.straight, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(value.height, Catch::Matchers::WithinAbs(96.0, 1e-9));
    REQUIRE(value.brushes.size() == 2u);

    const auto brushes = checkBrushesCleanAndDisjoint(value);
    // Brush 0: vertical riser [64..128], Brush 1: curved cap [128..160], all strictly u in [0, 32]
    CHECK_THAT(brushes[0].bounds().min.z(), Catch::Matchers::WithinAbs(64.0, 1e-6));
    CHECK_THAT(brushes[0].bounds().max.z(), Catch::Matchers::WithinAbs(128.0, 1e-6));
    CHECK_THAT(brushes[1].bounds().min.z(), Catch::Matchers::WithinAbs(128.0, 1e-6));
    CHECK_THAT(brushes[1].bounds().max.z(), Catch::Matchers::WithinAbs(160.0, 1e-6));
    for (const auto& b : brushes)
    {
      CHECK(b.bounds().min.y() >= -1e-6);
      CHECK(b.bounds().max.y() <= 32.0 + 1e-6);
    }
  }

  SECTION("19. Single-edge Bend pipe elbow + horizontal run: across = 96, lift = 0 on 32u face")
  {
    const auto pipeFace = makeRectFace(32.0, 32.0, 64.0);
    const auto input = EdgeSweepInput{pipeFace, vm::vec3d{0, 0, 1}, {0u}, 0u};

    const auto res = sweepFaceEdges(input, EdgeSweepParams{96.0, 0.0, 4, 0, 0.0});
    REQUIRE(res.is_success());
    const auto& value = res.value();
    CHECK(value.kind == EdgeSweepKind::Bend);
    CHECK_THAT(value.angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(value.radius, Catch::Matchers::WithinAbs(32.0, 1e-9));
    CHECK_THAT(value.riser, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(value.straight, Catch::Matchers::WithinAbs(64.0, 1e-9));
    CHECK_THAT(value.height, Catch::Matchers::WithinAbs(32.0, 1e-9));
    REQUIRE(value.brushes.size() == 2u);

    const auto brushes = checkBrushesCleanAndDisjoint(value);
    // Brush 0: 90 deg elbow [0, 32], Brush 1: 64u horizontal straight run [32, 96]
    CHECK_THAT(brushes[0].bounds().min.y(), Catch::Matchers::WithinAbs(0.0, 1e-6));
    CHECK_THAT(brushes[0].bounds().max.y(), Catch::Matchers::WithinAbs(32.0, 1e-6));
    CHECK_THAT(brushes[0].bounds().max.z(), Catch::Matchers::WithinAbs(96.0, 1e-6));
    CHECK_THAT(brushes[1].bounds().min.y(), Catch::Matchers::WithinAbs(32.0, 1e-6));
    CHECK_THAT(brushes[1].bounds().max.y(), Catch::Matchers::WithinAbs(96.0, 1e-6));
    CHECK_THAT(brushes[1].bounds().min.z(), Catch::Matchers::WithinAbs(64.0, 1e-6));
    CHECK_THAT(brushes[1].bounds().max.z(), Catch::Matchers::WithinAbs(96.0, 1e-6));
  }

  SECTION("20. Complete pipe bend: across = 96, lift = 96 on 32u face")
  {
    const auto pipeFace = makeRectFace(32.0, 32.0, 64.0);
    const auto input = EdgeSweepInput{pipeFace, vm::vec3d{0, 0, 1}, {0u}, 0u};

    const auto res = sweepFaceEdges(input, EdgeSweepParams{96.0, 96.0, 4, 0, 0.0});
    REQUIRE(res.is_success());
    const auto& value = res.value();
    CHECK(value.kind == EdgeSweepKind::Bend);
    CHECK_THAT(value.angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(value.radius, Catch::Matchers::WithinAbs(32.0, 1e-9));
    CHECK_THAT(value.riser, Catch::Matchers::WithinAbs(64.0, 1e-9));
    CHECK_THAT(value.straight, Catch::Matchers::WithinAbs(64.0, 1e-9));
    CHECK_THAT(value.height, Catch::Matchers::WithinAbs(96.0, 1e-9));
    REQUIRE(value.brushes.size() == 3u);

    const auto brushes = checkBrushesCleanAndDisjoint(value);
    // Brush 0: 64u vertical riser [64..128]
    CHECK_THAT(brushes[0].bounds().min.y(), Catch::Matchers::WithinAbs(0.0, 1e-6));
    CHECK_THAT(brushes[0].bounds().max.y(), Catch::Matchers::WithinAbs(32.0, 1e-6));
    CHECK_THAT(brushes[0].bounds().min.z(), Catch::Matchers::WithinAbs(64.0, 1e-6));
    CHECK_THAT(brushes[0].bounds().max.z(), Catch::Matchers::WithinAbs(128.0, 1e-6));
    // Brush 1: 32x32 90 deg elbow [128..160]
    CHECK_THAT(brushes[1].bounds().min.y(), Catch::Matchers::WithinAbs(0.0, 1e-6));
    CHECK_THAT(brushes[1].bounds().max.y(), Catch::Matchers::WithinAbs(32.0, 1e-6));
    CHECK_THAT(brushes[1].bounds().min.z(), Catch::Matchers::WithinAbs(128.0, 1e-6));
    CHECK_THAT(brushes[1].bounds().max.z(), Catch::Matchers::WithinAbs(160.0, 1e-6));
    // Brush 2: 64u horizontal run [32..96], z [128..160]
    CHECK_THAT(brushes[2].bounds().min.y(), Catch::Matchers::WithinAbs(32.0, 1e-6));
    CHECK_THAT(brushes[2].bounds().max.y(), Catch::Matchers::WithinAbs(96.0, 1e-6));
    CHECK_THAT(brushes[2].bounds().min.z(), Catch::Matchers::WithinAbs(128.0, 1e-6));
    CHECK_THAT(brushes[2].bounds().max.z(), Catch::Matchers::WithinAbs(160.0, 1e-6));
  }

  SECTION("21. Alt+wheel rolling Bend to 45 deg extrudes straight run along 45 deg exit tangent")
  {
    const auto pipeFace = makeRectFace(32.0, 32.0, 64.0);
    const auto input = EdgeSweepInput{pipeFace, vm::vec3d{0, 0, 1}, {0u}, 0u};

    // rollNotches = -2 at steps = 4 -> theta = 45 deg; across = 96 -> horizExt = 64 along 45 deg
    const auto res = sweepFaceEdges(input, EdgeSweepParams{96.0, 0.0, 4, -2, 0.0});
    REQUIRE(res.is_success());
    const auto& value = res.value();
    CHECK(value.kind == EdgeSweepKind::Bend);
    CHECK_THAT(value.angle, Catch::Matchers::WithinAbs(Quarter * 0.5, 1e-9));
    CHECK_THAT(value.straight, Catch::Matchers::WithinAbs(64.0, 1e-6));
    REQUIRE(value.brushes.size() == 2u);

    const auto brushes = checkBrushesCleanAndDisjoint(value);
    const double s45 = std::sin(Quarter * 0.5);
    const double expectedFarY = 32.0 + 64.0 * s45;
    const double expectedFarZ = 64.0 + 32.0 * s45 + 64.0 * s45;
    CHECK_THAT(brushes[1].bounds().max.y(), Catch::Matchers::WithinAbs(expectedFarY, 1e-5));
    CHECK_THAT(brushes[1].bounds().max.z(), Catch::Matchers::WithinAbs(expectedFarZ, 1e-5));
    CHECK_THAT(value.height, Catch::Matchers::WithinAbs(expectedFarZ - 64.0, 1e-5));

    // Setting both rollAngle and rollNotches must not double-add the roll offset.
    const auto bothSet = sweepFaceEdges(
      input, EdgeSweepParams{96.0, 0.0, 4, -2, 0.0, -Quarter * 0.5});
    REQUIRE(bothSet.is_success());
    CHECK_THAT(bothSet.value().angle, Catch::Matchers::WithinAbs(Quarter * 0.5, 1e-9));
  }

  SECTION("22. Non-regular 5+-edge chamfered rectangle Dome panels match in peak height and shared ribs")
  {
    // 128x64 rectangle with 16u corner chamfers (8 edges, unequal distances to centroid)
    const std::vector<vm::vec3d> chamferedRect{
      vm::vec3d{16.0, 0.0, 64.0},
      vm::vec3d{112.0, 0.0, 64.0},
      vm::vec3d{128.0, 16.0, 64.0},
      vm::vec3d{128.0, 48.0, 64.0},
      vm::vec3d{112.0, 64.0, 64.0},
      vm::vec3d{16.0, 64.0, 64.0},
      vm::vec3d{0.0, 48.0, 64.0},
      vm::vec3d{0.0, 16.0, 64.0},
    };
    const size_t m = chamferedRect.size();
    std::vector<size_t> allEdges(m);
    std::iota(allEdges.begin(), allEdges.end(), size_t{0u});
    const auto allInput = EdgeSweepInput{chamferedRect, vm::vec3d{0, 0, 1}, allEdges, 0u};

    for (const double g : {0.0, 8.0})
    {
      const double allReach = edgeSweepReach(allInput);
      const auto allRes =
        sweepFaceEdges(allInput, EdgeSweepParams{allReach, 0.0, 4, 0, g});
      REQUIRE(allRes.is_success());
      REQUIRE(allRes.value().brushes.size() == m);
      checkBrushesCleanAndDisjoint(allRes.value());

      for (size_t i = 0u; i < m; ++i)
      {
        const auto singleInput =
          EdgeSweepInput{chamferedRect, vm::vec3d{0, 0, 1}, {i}, i};
        const double singleReach = edgeSweepReach(singleInput);
        const auto singleRes =
          sweepFaceEdges(singleInput, EdgeSweepParams{singleReach, 0.0, 4, 0, g});
        REQUIRE(singleRes.is_success());
        CHECK(singleRes.value().kind == EdgeSweepKind::Dome);
        REQUIRE(singleRes.value().brushes.size() == 1u);
        CHECK_THAT(
          singleRes.value().height,
          Catch::Matchers::WithinAbs(allRes.value().height, 1e-6));

        // Exact vertex-for-vertex match with panel i of the all-edges Dome
        const auto& ptsSingle = singleRes.value().brushes[0];
        const auto& ptsAll = allRes.value().brushes[i];
        REQUIRE(ptsSingle.size() == ptsAll.size());
        for (size_t k = 0u; k < ptsSingle.size(); ++k)
        {
          CHECK(vm::is_equal(ptsSingle[k], ptsAll[k], 1e-6));
        }
      }
    }
  }

  SECTION("23. Thin 45-degree tilted wafer slices are rejected by face-normal thickness check")
  {
    // Right triangle clipped to R = 3.0 with steps = 16 produces 16 multi-slice wedges
    // whose 45-degree mid slices have (e, a, n) extents >= 2.0 yet face-normal thickness ~0.29 < 0.5.
    const std::vector<vm::vec3d> tri{
      vm::vec3d{0.0, 0.0, 64.0},
      vm::vec3d{64.0, 0.0, 64.0},
      vm::vec3d{0.0, 64.0, 64.0},
    };
    const auto input = EdgeSweepInput{tri, vm::vec3d{0, 0, 1}, {0u}, 0u};
    const auto res = sweepFaceEdges(input, EdgeSweepParams{3.0, 0.0, 16, 0, 0.0});
    REQUIRE(res.is_success());
    CHECK(res.value().dropped == 16u);
    CHECK(res.value().brushes.empty());
    CHECK_THAT(res.value().angle, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(res.value().height, Catch::Matchers::WithinAbs(0.0, 1e-9));
  }

  SECTION("24. Bend arcTurnAngle supports 45 deg, 135 deg, and 180 deg with multi-slice >90 deg")
  {
    const auto square = makeSquareFace(64.0);
    const auto input = EdgeSweepInput{square, vm::vec3d{0, 0, 1}, {0u}, 0u};

    // 45 deg: single convex brush for rectangular strip
    {
      EdgeSweepParams params{64.0, 0.0, 4, 0, 0.0};
      params.arcTurnAngle = 45.0;
      const auto res = sweepFaceEdges(input, params);
      REQUIRE(res.is_success());
      CHECK(res.value().kind == EdgeSweepKind::Bend);
      CHECK_THAT(res.value().angle, Catch::Matchers::WithinAbs(vm::to_radians(45.0), 1e-9));
      CHECK(res.value().brushes.size() == 1u);
      checkBrushesCleanAndDisjoint(res.value());
    }

    // 135 deg: multi-slice convex brushes (6 slices for steps=4), both unsnapped and grid-snapped
    for (const double g : {0.0, 8.0})
    {
      EdgeSweepParams params{64.0, 0.0, 4, 0, g};
      params.arcTurnAngle = 135.0;
      const auto res = sweepFaceEdges(input, params);
      REQUIRE(res.is_success());
      CHECK(res.value().kind == EdgeSweepKind::Bend);
      CHECK_THAT(res.value().angle, Catch::Matchers::WithinAbs(vm::to_radians(135.0), 1e-9));
      CHECK(res.value().brushes.size() == 6u);
      checkBrushesCleanAndDisjoint(res.value());
    }

    // 180 deg: full U-turn (8 slices for steps=4), ends at y=128, z=64, max z=128
    for (const double g : {0.0, 8.0})
    {
      EdgeSweepParams params{64.0, 0.0, 4, 0, g};
      params.arcTurnAngle = 180.0;
      const auto res = sweepFaceEdges(input, params);
      REQUIRE(res.is_success());
      CHECK(res.value().kind == EdgeSweepKind::Bend);
      CHECK_THAT(res.value().angle, Catch::Matchers::WithinAbs(vm::Cd::pi(), 1e-9));
      CHECK(res.value().brushes.size() == 8u);
      CHECK_THAT(res.value().height, Catch::Matchers::WithinAbs(64.0, 1e-6));
      const auto brushes = checkBrushesCleanAndDisjoint(res.value());
      double maxY = 0.0;
      for (const auto& b : brushes)
      {
        maxY = std::max(maxY, b.bounds().max.y());
      }
      CHECK_THAT(maxY, Catch::Matchers::WithinAbs(128.0, 1e-6));
      CHECK(containsPoint(res.value().brushes.back(), vm::vec3d{0.0, 128.0, 64.0}, 1e-6));
      CHECK(containsPoint(res.value().brushes.back(), vm::vec3d{64.0, 128.0, 64.0}, 1e-6));
    }

    // 180 deg with straight exit run (across = 96 -> 32u straight downward return leg)
    {
      EdgeSweepParams params{96.0, 0.0, 4, 0, 0.0};
      params.arcTurnAngle = 180.0;
      const auto res = sweepFaceEdges(input, params);
      REQUIRE(res.is_success());
      CHECK(res.value().brushes.size() == 9u);
      CHECK_THAT(res.value().straight, Catch::Matchers::WithinAbs(32.0, 1e-6));
      const auto brushes = checkBrushesCleanAndDisjoint(res.value());
      CHECK_THAT(brushes.back().bounds().min.z(), Catch::Matchers::WithinAbs(32.0, 1e-6));
      CHECK_THAT(brushes.back().bounds().max.y(), Catch::Matchers::WithinAbs(128.0, 1e-6));
    }
  }

  SECTION("25. Bend pitchAngle +30/-30 keeps flush base, exact launch tangent, riser, and straight exit")
  {
    const auto pipeFace = makeRectFace(32.0, 32.0, 64.0);
    const auto input = EdgeSweepInput{pipeFace, vm::vec3d{0, 0, 1}, {0u}, 0u};

    for (const double pitchDeg : {30.0, -30.0})
    {
      const double alpha = vm::to_radians(pitchDeg);
      const double cosA = std::cos(alpha);
      const double sinA = std::sin(alpha);

      // Pure curve (no riser, no straight)
      {
        EdgeSweepParams params{32.0, 0.0, 4, 0, 0.0};
        params.pitchAngle = pitchDeg;
        const auto res = sweepFaceEdges(input, params);
        REQUIRE(res.is_success());
        CHECK(res.value().kind == EdgeSweepKind::Bend);
        CHECK_THAT(res.value().angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
        REQUIRE(res.value().brushes.size() == 1u);
        checkBrushesCleanAndDisjoint(res.value());

        // Base sits flush on the face at z = 64
        CHECK(containsPoint(res.value().brushes.front(), vm::vec3d{0.0, 0.0, 64.0}, 1e-9));
        CHECK(containsPoint(res.value().brushes.front(), vm::vec3d{32.0, 32.0, 64.0}, 1e-9));

        // 90 deg station outer vertex lies at (0, 32 + 32*sin(alpha), 64 + 32*cos(alpha))
        const vm::vec3d expectedTop{0.0, 32.0 + 32.0 * sinA, 64.0 + 32.0 * cosA};
        CHECK(containsPoint(res.value().brushes.front(), expectedTop, 1e-6));

        // Station 1 (phi = 22.5 deg) matches exact pitched launch transform
        const double phi1 = Quarter / 4.0;
        const vm::vec3d expectedS1{
          0.0,
          32.0 - 32.0 * std::cos(phi1) + 32.0 * std::sin(phi1) * sinA,
          64.0 + 32.0 * std::sin(phi1) * cosA};
        CHECK(containsPoint(res.value().brushes.front(), expectedS1, 1e-6));
      }

      // Riser + curve + straight exit (across = 96, lift = 96 -> riser = 64 along nP, straight = 64 along +a)
      for (const double g : {0.0, 8.0})
      {
        EdgeSweepParams params{96.0, 96.0, 4, 0, g};
        params.pitchAngle = pitchDeg;
        const auto res = sweepFaceEdges(input, params);
        REQUIRE(res.is_success());
        CHECK(res.value().brushes.size() == 3u);
        CHECK_THAT(res.value().riser, Catch::Matchers::WithinAbs(64.0, 1e-6));
        CHECK(res.value().straight > 0.0);
        const auto brushes = checkBrushesCleanAndDisjoint(res.value());

        if (g == 0.0)
        {
          // Riser launches from (0, 0, 64) to (0, 64*sin(alpha), 64 + 64*cos(alpha)) -> exact pitch angle!
          const vm::vec3d riserBase{0.0, 0.0, 64.0};
          const vm::vec3d riserTop{0.0, 64.0 * sinA, 64.0 + 64.0 * cosA};
          CHECK(containsPoint(res.value().brushes[0], riserBase, 1e-6));
          CHECK(containsPoint(res.value().brushes[0], riserTop, 1e-6));
          const vm::vec3d launchDir = vm::normalize(riserTop - riserBase);
          const double launchAngleDeg =
            vm::to_degrees(std::atan2(launchDir.y(), launchDir.z()));
          CHECK_THAT(launchAngleDeg, Catch::Matchers::WithinAbs(pitchDeg, 1e-6));
          CHECK_THAT(res.value().straight, Catch::Matchers::WithinAbs(64.0, 1e-6));
        }
      }
    }

    // Fold and Dome respond cleanly to arcTurnAngle and pitchAngle without overlap
    const auto sq = makeSquareFace(64.0);
    {
      const auto foldInput = EdgeSweepInput{sq, vm::vec3d{0, 0, 1}, {0u, 2u}, 0u};
      EdgeSweepParams params{32.0, 0.0, 4, 0, 0.0};
      params.arcTurnAngle = 45.0;
      params.pitchAngle = 30.0;
      const auto res = sweepFaceEdges(foldInput, params);
      REQUIRE(res.is_success());
      CHECK_THAT(res.value().angle, Catch::Matchers::WithinAbs(vm::to_radians(45.0), 1e-9));
      const auto brushes = checkBrushesCleanAndDisjoint(res.value());
      checkBrushesInsideFacePrism(brushes, sq, vm::vec3d{0, 0, 1});
    }
    {
      const auto domeInput = EdgeSweepInput{sq, vm::vec3d{0, 0, 1}, {0u, 1u, 2u, 3u}, 0u};
      EdgeSweepParams params{32.0, 0.0, 4, 0, 0.0};
      params.arcTurnAngle = 60.0;
      params.pitchAngle = 30.0;
      const auto res = sweepFaceEdges(domeInput, params);
      REQUIRE(res.is_success());
      CHECK_THAT(res.value().angle, Catch::Matchers::WithinAbs(vm::to_radians(60.0), 1e-9));
      const auto brushes = checkBrushesCleanAndDisjoint(res.value());
      checkBrushesInsideFacePrism(brushes, sq, vm::vec3d{0, 0, 1});
    }

    // Pitched Dome at +75 deg and -30 deg emits multi-slice disjoint brushes without collapsing
    for (const double domePitch : {75.0, -30.0})
    {
      const auto domeInput = EdgeSweepInput{sq, vm::vec3d{0, 0, 1}, {0u, 1u, 2u, 3u}, 0u};
      EdgeSweepParams params{32.0, 0.0, 4, 0, 0.0};
      params.arcTurnAngle = 90.0;
      params.pitchAngle = domePitch;
      const auto res = sweepFaceEdges(domeInput, params);
      REQUIRE(res.is_success());
      CHECK(res.value().brushes.size() == 16u);
      CHECK(res.value().dropped == 0u);
      const auto brushes = checkBrushesCleanAndDisjoint(res.value());
      if (domePitch < 0.0)
      {
        // Negative pitch flares outside the 64x64 base footprint instead of clamping flat
        double maxExtent = 0.0;
        for (const auto& b : brushes)
        {
          maxExtent = std::max(maxExtent, b.bounds().max.x());
          maxExtent = std::max(maxExtent, b.bounds().max.y());
        }
        CHECK(maxExtent > 64.5);
      }
      else
      {
        checkBrushesInsideFacePrism(brushes, sq, vm::vec3d{0, 0, 1});
      }
    }

    // 180 deg Bend with grid snap on off-grid face (z = 65) and on-grid pitched riser
    {
      const std::vector<vm::vec3d> offGridFace{
        {0.0, 0.0, 65.0}, {32.0, 0.0, 65.0}, {32.0, 32.0, 65.0}, {0.0, 32.0, 65.0}};
      const auto offInput = EdgeSweepInput{offGridFace, vm::vec3d{0, 0, 1}, {0u}, 0u};
      EdgeSweepParams params{64.0, 0.0, 4, 0, 8.0};
      params.arcTurnAngle = 180.0;
      const auto res = sweepFaceEdges(offInput, params);
      REQUIRE(res.is_success());
      CHECK_THAT(res.value().angle, Catch::Matchers::WithinAbs(vm::Cd::pi(), 1e-6));
      CHECK(res.value().dropped == 0u);
      CHECK(res.value().straight > 0.0);
      checkBrushesCleanAndDisjoint(res.value());
    }
    {
      EdgeSweepParams params{96.0, 80.0, 4, 0, 8.0};
      params.arcTurnAngle = 180.0;
      params.pitchAngle = 30.0;
      const auto res = sweepFaceEdges(input, params);
      REQUIRE(res.is_success());
      CHECK_THAT(res.value().angle, Catch::Matchers::WithinAbs(vm::Cd::pi(), 1e-6));
      CHECK(res.value().dropped == 0u);
      CHECK(res.value().riser > 0.0);
      CHECK(res.value().straight > 0.0);
      checkBrushesCleanAndDisjoint(res.value());
    }

    // Negative-pitch Fold flares cleanly beyond folded edge rather than clipping vertical
    {
      const auto foldInput = EdgeSweepInput{sq, vm::vec3d{0, 0, 1}, {0u, 2u}, 0u};
      EdgeSweepParams params{32.0, 0.0, 4, 0, 0.0};
      params.arcTurnAngle = 90.0;
      params.pitchAngle = -30.0;
      const auto res = sweepFaceEdges(foldInput, params);
      REQUIRE(res.is_success());
      CHECK(res.value().brushes.size() == 2u);
      CHECK(res.value().dropped == 0u);
      const auto brushes = checkBrushesCleanAndDisjoint(res.value());
      double minY = 0.0;
      double maxY = 64.0;
      for (const auto& b : brushes)
      {
        minY = std::min(minY, b.bounds().min.y());
        maxY = std::max(maxY, b.bounds().max.y());
      }
      CHECK(minY < -0.5);
      CHECK(maxY > 64.5);
    }
  }

  SECTION("19. EdgeSweepKind::Straight strip extrusion")
  {
    const auto sq = makeSquareFace(64.0);
    const auto oneEdge = EdgeSweepInput{sq, vm::vec3d{0, 0, 1}, {0u}, 0u};

    // Partial strip: across = 32, lift = 48 -> 64x32x48 prism
    {
      EdgeSweepParams params{32.0, 48.0, 4, 0, 0.0};
      params.straightOnly = true;
      const auto res = sweepFaceEdges(oneEdge, params);
      REQUIRE(res.is_success());
      const auto& val = res.value();
      CHECK(val.kind == EdgeSweepKind::Straight);
      CHECK_THAT(val.angle, Catch::Matchers::WithinAbs(0.0, 1e-9));
      CHECK_THAT(val.radius, Catch::Matchers::WithinAbs(32.0, 1e-9));
      CHECK_THAT(val.riser, Catch::Matchers::WithinAbs(48.0, 1e-9));
      CHECK_THAT(val.innerRadius, Catch::Matchers::WithinAbs(48.0, 1e-9));
      CHECK_THAT(val.straight, Catch::Matchers::WithinAbs(48.0, 1e-9));
      CHECK_THAT(val.height, Catch::Matchers::WithinAbs(48.0, 1e-9));
      REQUIRE(val.brushes.size() == 1u);
      const auto built = checkBrushesCleanAndDisjoint(val);
      CHECK(built.front().bounds() == vm::bbox3d{{0.0, 0.0, 64.0}, {64.0, 32.0, 112.0}});
    }

    // Full face: across = 96 (>= 64), lift = 48 -> full 64x64x48 prism
    {
      EdgeSweepParams params{96.0, 48.0, 4, 0, 0.0};
      params.straightOnly = true;
      const auto res = sweepFaceEdges(oneEdge, params);
      REQUIRE(res.is_success());
      const auto& val = res.value();
      CHECK(val.kind == EdgeSweepKind::Straight);
      CHECK_THAT(val.radius, Catch::Matchers::WithinAbs(64.0, 1e-9));
      CHECK_THAT(val.straight, Catch::Matchers::WithinAbs(48.0, 1e-9));
      const auto built = checkBrushesCleanAndDisjoint(val);
      CHECK(built.front().bounds() == vm::bbox3d{{0.0, 0.0, 64.0}, {64.0, 64.0, 112.0}});
    }

    // Grid snap: off-grid face z = 65 with gridSize = 8 snaps top plane and strip width
    {
      const auto offSq = makeSquareFace(65.0);
      const auto offInput = EdgeSweepInput{offSq, vm::vec3d{0, 0, 1}, {0u}, 0u};
      EdgeSweepParams params{29.0, 26.0, 4, 0, 8.0};
      params.straightOnly = true;
      const auto res = sweepFaceEdges(offInput, params);
      REQUIRE(res.is_success());
      const auto& val = res.value();
      CHECK(val.kind == EdgeSweepKind::Straight);
      CHECK_THAT(val.radius, Catch::Matchers::WithinAbs(32.0, 1e-9));
      // faceN = 65, 65 + 26 = 91 -> snapped to 88 -> extLen = 23
      CHECK_THAT(val.straight, Catch::Matchers::WithinAbs(23.0, 1e-9));
      const auto built = checkBrushesCleanAndDisjoint(val);
      CHECK_THAT(built.front().bounds().max.z(), Catch::Matchers::WithinAbs(88.0, 1e-9));
      CHECK_THAT(built.front().bounds().max.y(), Catch::Matchers::WithinAbs(32.0, 1e-9));
    }

    // Pitch angle tilts the extrusion along n*cos(a) + a*sin(a)
    {
      EdgeSweepParams params{32.0, 64.0, 4, 0, 0.0};
      params.pitchAngle = 30.0;
      params.straightOnly = true;
      const auto res = sweepFaceEdges(oneEdge, params);
      REQUIRE(res.is_success());
      const auto& val = res.value();
      CHECK(val.kind == EdgeSweepKind::Straight);
      CHECK_THAT(val.straight, Catch::Matchers::WithinAbs(64.0, 1e-9));
      CHECK_THAT(
        val.height, Catch::Matchers::WithinAbs(64.0 * std::cos(vm::to_radians(30.0)), 1e-6));
      const auto built = checkBrushesCleanAndDisjoint(val);
      CHECK_THAT(
        built.front().bounds().max.y(),
        Catch::Matchers::WithinAbs(32.0 + 64.0 * std::sin(vm::to_radians(30.0)), 1e-6));
    }

    // 2-edge straight extrusion uses full face extent regardless of across
    {
      const auto twoEdges = EdgeSweepInput{sq, vm::vec3d{0, 0, 1}, {0u, 2u}, 0u};
      EdgeSweepParams params{8.0, 32.0, 4, 0, 0.0};
      params.straightOnly = true;
      const auto res = sweepFaceEdges(twoEdges, params);
      REQUIRE(res.is_success());
      const auto& val = res.value();
      CHECK(val.kind == EdgeSweepKind::Straight);
      CHECK_THAT(val.radius, Catch::Matchers::WithinAbs(64.0, 1e-9));
      const auto built = checkBrushesCleanAndDisjoint(val);
      CHECK(built.front().bounds() == vm::bbox3d{{0.0, 0.0, 64.0}, {64.0, 64.0, 96.0}});
    }

    // Zero length or zero strip width returns empty Straight result
    {
      EdgeSweepParams zeroLen{32.0, 0.0, 4, 0, 0.0};
      zeroLen.straightOnly = true;
      const auto resLen = sweepFaceEdges(oneEdge, zeroLen);
      REQUIRE(resLen.is_success());
      CHECK(resLen.value().kind == EdgeSweepKind::Straight);
      CHECK(resLen.value().brushes.empty());

      EdgeSweepParams zeroWidth{0.0, 32.0, 4, 0, 0.0};
      zeroWidth.straightOnly = true;
      const auto resWidth = sweepFaceEdges(oneEdge, zeroWidth);
      REQUIRE(resWidth.is_success());
      CHECK(resWidth.value().kind == EdgeSweepKind::Straight);
      CHECK(resWidth.value().brushes.empty());
    }
  }

  SECTION("20. Multi-brush solver: Cases #1-#4, convergent pillars, cyclic swirl, mixed Fold+Bend")
  {
    const auto makeCand = [](
                            const size_t fi,
                            const vm::vec3d& n,
                            const vm::vec3d& a,
                            const vm::vec3d& e,
                            const double reach = 64.0,
                            const bool front = true) {
      return MultiSweepFaceCandidate{
        fi, vm::normalize(n), vm::normalize(a), vm::normalize(e), reach, front};
    };

    // Guards: < 2 brushes, zero dragDir, empty candidates
    {
      const MultiSweepBrushCandidate single{
        {0, 0, 64}, false, {makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0})}};
      CHECK_FALSE(resolveMultiBrushSweep({single}, {1, 0, 0}).has_value());
      CHECK_FALSE(resolveMultiBrushSweep({single, single}, {0, 0, 0}).has_value());
      const MultiSweepBrushCandidate empty{{64, 0, 64}, false, {}};
      CHECK_FALSE(resolveMultiBrushSweep({single, empty}, {1, 0, 0}).has_value());
      // Drag opposite both faces on B_0 -> nullopt
      CHECK_FALSE(resolveMultiBrushSweep({single, single}, {-1, 0, 0}).has_value());
    }

    // Case #1: Facing inner walls dragged DOWN -> Mirrored + mirrorLiftFromPrimary
    {
      const MultiSweepBrushCandidate leftInner{
        {-32, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};
      const MultiSweepBrushCandidate rightInner{
        {32, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};

      const auto plan = resolveMultiBrushSweep({leftInner, rightInner}, {0, 0, -1});
      REQUIRE(plan.has_value());
      CHECK(plan->mode == MultiSweepGroupMode::Mirrored);
      CHECK_FALSE(plan->symmetricLockstep);
      REQUIRE(plan->brushes.size() == 2u);
      CHECK(plan->brushes[0].faceIndex == 1u);
      CHECK(plan->brushes[1].faceIndex == 1u);
      CHECK_FALSE(plan->brushes[0].straightOnly);
      CHECK_FALSE(plan->brushes[1].straightOnly);
      CHECK(plan->brushes[1].mirrorLiftFromPrimary);

      // Drag down 48 and toward center (+16 along +x): both walls get across=48, lift=16
      const auto drives = evaluateMultiBrushSweep(*plan, {16, 0, -48}, 1024.0, 8.0);
      REQUIRE(drives.size() == 2u);
      CHECK_THAT(drives[0].across, Catch::Matchers::WithinAbs(48.0, 1e-9));
      CHECK_THAT(drives[0].lift, Catch::Matchers::WithinAbs(16.0, 1e-9));
      CHECK_THAT(drives[1].across, Catch::Matchers::WithinAbs(48.0, 1e-9));
      CHECK_THAT(drives[1].lift, Catch::Matchers::WithinAbs(16.0, 1e-9));
    }

    // Case #1B: 2 and 4 outer-edge pillars dragged inward toward centroid -> Mirrored lockstep
    {
      const MultiSweepBrushCandidate westPillar{
        {-128, 0, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};
      const MultiSweepBrushCandidate eastPillar{
        {128, 0, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};
      const MultiSweepBrushCandidate southPillar{
        {0, -128, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {0, 1, 0}, {1, 0, 0}),
          makeCand(1u, {0, -1, 0}, {0, 0, -1}, {1, 0, 0}),
        }};
      const MultiSweepBrushCandidate northPillar{
        {0, 128, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {0, -1, 0}, {1, 0, 0}),
          makeCand(1u, {0, 1, 0}, {0, 0, -1}, {1, 0, 0}),
        }};

      const auto plan2 = resolveMultiBrushSweep({westPillar, eastPillar}, {1, 0, 0});
      REQUIRE(plan2.has_value());
      CHECK(plan2->mode == MultiSweepGroupMode::Mirrored);
      CHECK(plan2->symmetricLockstep);
      const auto drives2 = evaluateMultiBrushSweep(*plan2, {40, 0, 16}, 1024.0, 8.0);
      REQUIRE(drives2.size() == 2u);
      CHECK_THAT(drives2[0].across, Catch::Matchers::WithinAbs(40.0, 1e-9));
      CHECK_THAT(drives2[1].across, Catch::Matchers::WithinAbs(40.0, 1e-9));
      CHECK_THAT(drives2[0].lift, Catch::Matchers::WithinAbs(16.0, 1e-9));
      CHECK_THAT(drives2[1].lift, Catch::Matchers::WithinAbs(16.0, 1e-9));

      const auto plan4 = resolveMultiBrushSweep(
        {westPillar, eastPillar, southPillar, northPillar}, {1, 0, 0});
      REQUIRE(plan4.has_value());
      CHECK(plan4->mode == MultiSweepGroupMode::Mirrored);
      CHECK(plan4->symmetricLockstep);
      REQUIRE(plan4->brushes.size() == 4u);
      const auto drives4 = evaluateMultiBrushSweep(*plan4, {48, 0, 8}, 1024.0, 8.0);
      REQUIRE(drives4.size() == 4u);
      for (const auto& d : drives4)
      {
        CHECK_THAT(d.across, Catch::Matchers::WithinAbs(48.0, 1e-9));
        CHECK_THAT(d.lift, Catch::Matchers::WithinAbs(8.0, 1e-9));
        CHECK_FALSE(d.straightOnly);
      }
    }

    // Case #2: Heterogenous straight strip + bend, parallel expansion, AND reverse grab
    {
      const MultiSweepBrushCandidate leftBrush{
        {-32, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};
      const MultiSweepBrushCandidate rightBrush{
        {32, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};

      // Grab bending brush (rightBrush first) and drag RIGHT (+x)
      const auto planFromBend = resolveMultiBrushSweep({rightBrush, leftBrush}, {1, 0, 0});
      REQUIRE(planFromBend.has_value());
      CHECK(planFromBend->mode == MultiSweepGroupMode::Heterogenous);
      CHECK_FALSE(planFromBend->symmetricLockstep);
      CHECK(planFromBend->brushes[0].faceIndex == 0u);
      CHECK_FALSE(planFromBend->brushes[0].straightOnly);
      CHECK(planFromBend->brushes[1].faceIndex == 1u);
      CHECK(planFromBend->brushes[1].straightOnly);

      // Straight strip matches bend R = 32 when moving purely +x
      const auto drivesPure = evaluateMultiBrushSweep(*planFromBend, {32, 0, 0}, 1024.0, 8.0);
      REQUIRE(drivesPure.size() == 2u);
      CHECK_THAT(drivesPure[0].across, Catch::Matchers::WithinAbs(32.0, 1e-9));
      CHECK_FALSE(drivesPure[0].straightOnly);
      CHECK(drivesPure[1].straightOnly);
      CHECK_THAT(drivesPure[1].lift, Catch::Matchers::WithinAbs(32.0, 1e-9));
      CHECK_THAT(drivesPure[1].across, Catch::Matchers::WithinAbs(32.0, 1e-9));

      // Moving along straight face's inward (-z) expands strip width up to reach (64)
      const auto drivesExpanded =
        evaluateMultiBrushSweep(*planFromBend, {32, 0, -16}, 1024.0, 8.0);
      CHECK_THAT(drivesExpanded[1].lift, Catch::Matchers::WithinAbs(32.0, 1e-9));
      CHECK_THAT(drivesExpanded[1].across, Catch::Matchers::WithinAbs(48.0, 1e-9));

      // Reverse grab: grabbing straight-extruding brush (leftBrush first) dragging RIGHT (or slightly down)
      const auto planFromStraight =
        resolveMultiBrushSweep({leftBrush, rightBrush}, {1, 0, -0.25});
      REQUIRE(planFromStraight.has_value());
      CHECK(planFromStraight->mode == MultiSweepGroupMode::Heterogenous);
      CHECK(planFromStraight->brushes[0].faceIndex == 1u);
      CHECK(planFromStraight->brushes[0].straightOnly);
      CHECK(planFromStraight->brushes[1].faceIndex == 0u);
      CHECK_FALSE(planFromStraight->brushes[1].straightOnly);

      const auto drivesRev =
        evaluateMultiBrushSweep(*planFromStraight, {32, 0, -16}, 1024.0, 8.0);
      CHECK(drivesRev[0].straightOnly);
      CHECK_THAT(drivesRev[0].lift, Catch::Matchers::WithinAbs(32.0, 1e-9));
      CHECK_THAT(drivesRev[0].across, Catch::Matchers::WithinAbs(48.0, 1e-9));
      CHECK_FALSE(drivesRev[1].straightOnly);
      CHECK_THAT(drivesRev[1].across, Catch::Matchers::WithinAbs(32.0, 1e-9));
    }

    // Case #3: Identical parallel & 30-degree angled faces
    {
      const MultiSweepBrushCandidate b0{
        {-64, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};
      const MultiSweepBrushCandidate b1Parallel{
        {64, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};
      const auto planPar = resolveMultiBrushSweep({b0, b1Parallel}, {1, 0, 0});
      REQUIRE(planPar.has_value());
      CHECK(planPar->mode == MultiSweepGroupMode::Identical);
      const auto dPar = evaluateMultiBrushSweep(*planPar, {48, 0, 16}, 1024.0, 8.0);
      CHECK_THAT(dPar[0].across, Catch::Matchers::WithinAbs(48.0, 1e-9));
      CHECK_THAT(dPar[1].across, Catch::Matchers::WithinAbs(48.0, 1e-9));
      CHECK_THAT(dPar[0].lift, Catch::Matchers::WithinAbs(16.0, 1e-9));
      CHECK_THAT(dPar[1].lift, Catch::Matchers::WithinAbs(16.0, 1e-9));

      // 30-degree tilted brush (within 45 deg): still Identical
      const double rad30 = vm::to_radians(30.0);
      const MultiSweepBrushCandidate b1Tilted{
        {64, 32, 64},
        false,
        {
          makeCand(
            0u,
            {-std::sin(rad30), 0, std::cos(rad30)},
            {std::cos(rad30), 0, std::sin(rad30)},
            {0, 1, 0}),
          makeCand(
            1u,
            {-std::cos(rad30), 0, -std::sin(rad30)},
            {std::sin(rad30), 0, -std::cos(rad30)},
            {0, 1, 0}),
        }};
      const auto planTilt = resolveMultiBrushSweep({b0, b1Tilted}, {1, 0, 0});
      REQUIRE(planTilt.has_value());
      CHECK(planTilt->mode == MultiSweepGroupMode::Identical);
      CHECK(planTilt->brushes[0].faceIndex == 0u);
      CHECK(planTilt->brushes[1].faceIndex == 0u);
    }

    // Case #4 Top & Bottom: Radial with coherent bend-axis handedness from EITHER brush
    {
      // Top diagram: Left bends right over top (n=+z, a=+x, w=+y); Right bends down over right face (n=+x, a=-z, w=+y)
      const MultiSweepBrushCandidate topLeft{
        {-64, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};
      const MultiSweepBrushCandidate topRight{
        {64, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};

      const auto planTopL = resolveMultiBrushSweep({topLeft, topRight}, {1, 0, -1});
      REQUIRE(planTopL.has_value());
      CHECK(planTopL->mode == MultiSweepGroupMode::Radial);
      CHECK(planTopL->brushes[0].faceIndex == 0u);
      CHECK(planTopL->brushes[1].faceIndex == 1u);
      CHECK(
        vm::dot(
          vm::cross(planTopL->brushes[0].normal, planTopL->brushes[0].inward),
          vm::cross(planTopL->brushes[1].normal, planTopL->brushes[1].inward))
        > 0.99);

      const auto planTopR = resolveMultiBrushSweep({topRight, topLeft}, {1, 0, -1});
      REQUIRE(planTopR.has_value());
      CHECK(planTopR->mode == MultiSweepGroupMode::Radial);
      CHECK(planTopR->brushes[0].faceIndex == 1u);
      CHECK(planTopR->brushes[1].faceIndex == 0u);

      // Bottom diagram: Left bottom-left edge (n=-x, a=+z, w=+y); Right top-left edge (n=+z, a=+x, w=+y)
      const MultiSweepBrushCandidate botLeft{
        {-64, 32, 0},
        false,
        {
          makeCand(0u, {-1, 0, 0}, {0, 0, 1}, {0, 1, 0}),
          makeCand(1u, {0, 0, -1}, {1, 0, 0}, {0, 1, 0}),
        }};
      const MultiSweepBrushCandidate botRight{
        {0, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};

      const auto planBotL = resolveMultiBrushSweep({botLeft, botRight}, {1, 0, 1});
      REQUIRE(planBotL.has_value());
      CHECK(planBotL->mode == MultiSweepGroupMode::Radial);
      CHECK(planBotL->brushes[0].faceIndex == 0u);
      CHECK(planBotL->brushes[1].faceIndex == 0u);

      const auto planBotR = resolveMultiBrushSweep({botRight, botLeft}, {1, 0, 1});
      REQUIRE(planBotR.has_value());
      CHECK(planBotR->mode == MultiSweepGroupMode::Radial);
      CHECK(planBotR->brushes[0].faceIndex == 0u);
      CHECK(planBotR->brushes[1].faceIndex == 0u);
    }

    // 4-pillar Cyclic Tangential Radial Swirl (CCW around origin)
    {
      const MultiSweepBrushCandidate eastSwirl{
        {96, 0, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {0, 1, 0}, {1, 0, 0}),
          makeCand(1u, {0, -1, 0}, {0, 0, -1}, {1, 0, 0}),
        }};
      const MultiSweepBrushCandidate northSwirl{
        {0, 96, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};
      const MultiSweepBrushCandidate westSwirl{
        {-96, 0, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {0, -1, 0}, {1, 0, 0}),
          makeCand(1u, {0, 1, 0}, {0, 0, -1}, {1, 0, 0}),
        }};
      const MultiSweepBrushCandidate southSwirl{
        {0, -96, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};

      const auto planSwirl = resolveMultiBrushSweep(
        {eastSwirl, northSwirl, westSwirl, southSwirl}, {0, 1, 0});
      REQUIRE(planSwirl.has_value());
      CHECK(planSwirl->mode == MultiSweepGroupMode::Radial);
      CHECK(planSwirl->symmetricLockstep);
      REQUIRE(planSwirl->brushes.size() == 4u);
      const auto drivesSwirl = evaluateMultiBrushSweep(*planSwirl, {0, 32, 8}, 1024.0, 8.0);
      REQUIRE(drivesSwirl.size() == 4u);
      for (const auto& d : drivesSwirl)
      {
        CHECK_THAT(d.across, Catch::Matchers::WithinAbs(32.0, 1e-9));
        CHECK_THAT(d.lift, Catch::Matchers::WithinAbs(8.0, 1e-9));
      }
    }

    // Mixed Fold (fixedFace, opposite first edge) + Bend
    {
      const MultiSweepBrushCandidate bendBrush{
        {-64, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 64.0),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}, 64.0),
        }};
      const MultiSweepBrushCandidate foldBrush{
        {64, 32, 64},
        true,
        {
          // First edge happens to have inward (-1, 0, 0) opposite to drag (+1, 0, 0)
          makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}, 32.0),
        }};
      const auto planMixed = resolveMultiBrushSweep({bendBrush, foldBrush}, {1, 0, 0});
      REQUIRE(planMixed.has_value());
      const auto drivesMixed = evaluateMultiBrushSweep(*planMixed, {32, 0, 0}, 1024.0, 8.0);
      REQUIRE(drivesMixed.size() == 2u);
      CHECK_THAT(drivesMixed[0].across, Catch::Matchers::WithinAbs(32.0, 1e-9));
      CHECK_THAT(drivesMixed[1].across, Catch::Matchers::WithinAbs(32.0, 1e-9));
    }
  }

  SECTION(
    "21. Multi-brush solver edge cases: drifted convergent, 4-wall courtyard, angled Case #4, "
    "height inequalities, 3-brush heterogenous")
  {
    const auto makeCand = [](
                            const size_t fi,
                            const vm::vec3d& n,
                            const vm::vec3d& a,
                            const vm::vec3d& e,
                            const double reach = 64.0,
                            const bool front = true) {
      return MultiSweepFaceCandidate{
        fi, vm::normalize(n), vm::normalize(a), vm::normalize(e), reach, front};
    };

    // Case #1B with 15-20 deg hand drift (upward, downward, and lateral) still triggers Convergent Mirrored lockstep
    {
      const MultiSweepBrushCandidate westPillar{
        {-128, 0, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};
      const MultiSweepBrushCandidate eastPillar{
        {128, 0, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};
      const MultiSweepBrushCandidate southPillar{
        {0, -128, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {0, 1, 0}, {1, 0, 0}),
          makeCand(1u, {0, -1, 0}, {0, 0, -1}, {1, 0, 0}),
        }};
      const MultiSweepBrushCandidate northPillar{
        {0, 128, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {0, -1, 0}, {1, 0, 0}),
          makeCand(1u, {0, 1, 0}, {0, 0, -1}, {1, 0, 0}),
        }};

      const double rad20 = vm::to_radians(20.0);
      const std::vector<vm::vec3d> driftedInwardDirs = {
        {std::cos(rad20), 0.0, -std::sin(rad20)}, // 20 deg downward drift
        {std::cos(rad20), 0.0, std::sin(rad20)},  // 20 deg upward drift
        {std::cos(rad20), std::sin(rad20), 0.0},  // 20 deg lateral drift
      };
      for (const auto& dir : driftedInwardDirs)
      {
        const auto plan2 = resolveMultiBrushSweep({westPillar, eastPillar}, dir);
        REQUIRE(plan2.has_value());
        CHECK(plan2->mode == MultiSweepGroupMode::Mirrored);
        CHECK(plan2->symmetricLockstep);
        CHECK(plan2->brushes[0].faceIndex == 0u);
        CHECK(plan2->brushes[1].faceIndex == 0u);

        const auto plan4 = resolveMultiBrushSweep(
          {westPillar, eastPillar, southPillar, northPillar}, dir);
        REQUIRE(plan4.has_value());
        CHECK(plan4->mode == MultiSweepGroupMode::Mirrored);
        CHECK(plan4->symmetricLockstep);
        for (const auto& rb : plan4->brushes)
        {
          CHECK(rb.faceIndex == 0u);
        }
      }

      // Grabbing eastPillar with 20 deg downward drift toward center (-x) also triggers Mirrored lockstep
      const auto planEast = resolveMultiBrushSweep(
        {eastPillar, westPillar}, {-std::cos(rad20), 0.0, -std::sin(rad20)});
      REQUIRE(planEast.has_value());
      CHECK(planEast->mode == MultiSweepGroupMode::Mirrored);
      CHECK(planEast->symmetricLockstep);
    }

    // 4-wall courtyard facing inner walls dragged DOWN + INWARD -> ALL 4 walls mirror lift symmetrically
    {
      const MultiSweepBrushCandidate westWall{
        {-64, 0, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};
      const MultiSweepBrushCandidate eastWall{
        {64, 0, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};
      const MultiSweepBrushCandidate southWall{
        {0, -64, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {0, -1, 0}, {1, 0, 0}),
          makeCand(1u, {0, 1, 0}, {0, 0, -1}, {1, 0, 0}),
        }};
      const MultiSweepBrushCandidate northWall{
        {0, 64, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {0, 1, 0}, {1, 0, 0}),
          makeCand(1u, {0, -1, 0}, {0, 0, -1}, {1, 0, 0}),
        }};

      const auto planCourt = resolveMultiBrushSweep(
        {westWall, eastWall, southWall, northWall}, {0, 0, -1});
      REQUIRE(planCourt.has_value());
      CHECK(planCourt->mode == MultiSweepGroupMode::Mirrored);
      REQUIRE(planCourt->brushes.size() == 4u);
      for (size_t i = 1u; i < 4u; ++i)
      {
        CHECK(planCourt->brushes[i].mirrorLiftFromPrimary);
      }

      const auto drivesCourt =
        evaluateMultiBrushSweep(*planCourt, {16, 0, -48}, 1024.0, 8.0);
      REQUIRE(drivesCourt.size() == 4u);
      for (const auto& d : drivesCourt)
      {
        CHECK_THAT(d.across, Catch::Matchers::WithinAbs(48.0, 1e-9));
        CHECK_THAT(d.lift, Catch::Matchers::WithinAbs(16.0, 1e-9));
      }
    }

    // Angled Case #4 Top: right brush tilted 30 deg CCW pitch AND 30/50 deg yaw, from EITHER grabbed brush
    {
      const MultiSweepBrushCandidate topLeft{
        {-64, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}),
        }};

      // 30 deg CCW pitch around +Y
      const double rad30 = vm::to_radians(30.0);
      const MultiSweepBrushCandidate topRightPitch30{
        {64, 32, 64},
        false,
        {
          makeCand(
            0u,
            {-std::sin(rad30), 0, std::cos(rad30)},
            {-std::cos(rad30), 0, -std::sin(rad30)},
            {0, 1, 0}),
          makeCand(
            1u,
            {std::cos(rad30), 0, std::sin(rad30)},
            {std::sin(rad30), 0, -std::cos(rad30)},
            {0, 1, 0}),
        }};

      const auto planPitchL =
        resolveMultiBrushSweep({topLeft, topRightPitch30}, {1, 0, -1});
      REQUIRE(planPitchL.has_value());
      CHECK(planPitchL->mode == MultiSweepGroupMode::Radial);
      CHECK(planPitchL->brushes[0].faceIndex == 0u);
      CHECK(planPitchL->brushes[1].faceIndex == 1u);
      CHECK(
        vm::dot(
          vm::cross(planPitchL->brushes[0].normal, planPitchL->brushes[0].inward),
          vm::cross(planPitchL->brushes[1].normal, planPitchL->brushes[1].inward))
        > 0.99);

      const auto planPitchR =
        resolveMultiBrushSweep({topRightPitch30, topLeft}, {1, 0, -1});
      REQUIRE(planPitchR.has_value());
      CHECK(planPitchR->mode == MultiSweepGroupMode::Radial);
      CHECK(planPitchR->brushes[0].faceIndex == 1u);
      CHECK(planPitchR->brushes[1].faceIndex == 0u);

      // 50 deg yaw around +Z
      const double rad50 = vm::to_radians(50.0);
      const MultiSweepBrushCandidate topRightYaw50{
        {64, 32, 64},
        false,
        {
          makeCand(
            0u,
            {0, 0, 1},
            {-std::cos(rad50), -std::sin(rad50), 0},
            {-std::sin(rad50), std::cos(rad50), 0}),
          makeCand(
            1u,
            {std::cos(rad50), std::sin(rad50), 0},
            {0, 0, -1},
            {-std::sin(rad50), std::cos(rad50), 0}),
        }};

      const auto planYawL = resolveMultiBrushSweep({topLeft, topRightYaw50}, {1, 0, -1});
      REQUIRE(planYawL.has_value());
      CHECK(planYawL->mode == MultiSweepGroupMode::Radial);
      CHECK(planYawL->brushes[0].faceIndex == 0u);
      CHECK(planYawL->brushes[1].faceIndex == 1u);

      const auto planYawR = resolveMultiBrushSweep({topRightYaw50, topLeft}, {1, 0, -1});
      REQUIRE(planYawR.has_value());
      CHECK(planYawR->mode == MultiSweepGroupMode::Radial);
      CHECK(planYawR->brushes[0].faceIndex == 1u);
      CHECK(planYawR->brushes[1].faceIndex == 0u);
    }

    // Case #2 Heterogenous height inequalities (w_L > w_R and w_L < w_R) & smooth parallel expansion
    {
      // Taller straight brush (w_L = 128) paired with shorter bend brush (w_R = 48)
      const MultiSweepBrushCandidate tallLeft{
        {-32, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}, 64.0),
          makeCand(1u, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}, 128.0),
        }};
      const MultiSweepBrushCandidate shortRight{
        {32, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 48.0),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}, 64.0),
        }};

      const auto planTall = resolveMultiBrushSweep({shortRight, tallLeft}, {1, 0, 0});
      REQUIRE(planTall.has_value());
      CHECK(planTall->mode == MultiSweepGroupMode::Heterogenous);

      // Drag right +80 (beyond w_R = 48): straight strip width matches R's clamped curve width 48
      const auto dClamped = evaluateMultiBrushSweep(*planTall, {80, 0, 0}, 1024.0, 8.0);
      CHECK_THAT(dClamped[0].across, Catch::Matchers::WithinAbs(80.0, 1e-9));
      CHECK(dClamped[1].straightOnly);
      CHECK_THAT(dClamped[1].lift, Catch::Matchers::WithinAbs(80.0, 1e-9));
      CHECK_THAT(dClamped[1].across, Catch::Matchers::WithinAbs(48.0, 1e-9));

      // Drag right +80 and down -32: strip expands smoothly from 48 to 80 (still <= w_L = 128)
      const auto dExpanded = evaluateMultiBrushSweep(*planTall, {80, 0, -32}, 1024.0, 8.0);
      CHECK_THAT(dExpanded[1].across, Catch::Matchers::WithinAbs(80.0, 1e-9));
      CHECK_THAT(dExpanded[1].lift, Catch::Matchers::WithinAbs(80.0, 1e-9));

      // Drag right +80 and down -96: strip clamps cleanly to w_L = 128
      const auto dMax = evaluateMultiBrushSweep(*planTall, {80, 0, -96}, 1024.0, 8.0);
      CHECK_THAT(dMax[1].across, Catch::Matchers::WithinAbs(128.0, 1e-9));

      // Shorter straight brush (off-grid w_L = 30) paired with taller bend brush (w_R = 64)
      const MultiSweepBrushCandidate shortLeft{
        {-32, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}, 64.0),
          makeCand(1u, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}, 30.0),
        }};
      const MultiSweepBrushCandidate tallRight{
        {32, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 64.0),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}, 64.0),
        }};

      const auto planShort = resolveMultiBrushSweep({shortLeft, tallRight}, {1, 0, 0});
      REQUIRE(planShort.has_value());
      CHECK(planShort->mode == MultiSweepGroupMode::Heterogenous);
      // Drag right +16 (< w_L): strip matches 16
      const auto dSmall = evaluateMultiBrushSweep(*planShort, {16, 0, 0}, 1024.0, 8.0);
      CHECK_THAT(dSmall[0].across, Catch::Matchers::WithinAbs(16.0, 1e-9));
      // Drag right +48 (> w_L = 30): strip clamps cleanly to full face 30 (does not snap down to 24)
      const auto dFull = evaluateMultiBrushSweep(*planShort, {48, 0, 0}, 1024.0, 8.0);
      CHECK_THAT(dFull[0].across, Catch::Matchers::WithinAbs(30.0, 1e-9));
      CHECK_THAT(dFull[0].lift, Catch::Matchers::WithinAbs(48.0, 1e-9));
    }

    // 3-brush Heterogenous: 2 Bend + 1 Straight, AND 1 Fold + 1 Bend + 1 Straight (multiple grab orders)
    {
      const MultiSweepBrushCandidate straightB{
        {-64, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}, 64.0),
          makeCand(1u, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}, 64.0),
        }};
      const MultiSweepBrushCandidate bendB1{
        {0, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 48.0),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}, 64.0),
        }};
      const MultiSweepBrushCandidate bendB2{
        {64, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 64.0),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}, 64.0),
        }};
      const MultiSweepBrushCandidate foldB{
        {128, 32, 64},
        true,
        {
          makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}, 32.0),
        }};

      // 2 Bend + 1 Straight (grabbing straight brush)
      const auto plan2B1S =
        resolveMultiBrushSweep({straightB, bendB1, bendB2}, {1, 0, 0});
      REQUIRE(plan2B1S.has_value());
      CHECK(plan2B1S->mode == MultiSweepGroupMode::Heterogenous);
      CHECK(plan2B1S->brushes[0].straightOnly);
      CHECK_FALSE(plan2B1S->brushes[1].straightOnly);
      CHECK_FALSE(plan2B1S->brushes[2].straightOnly);
      const auto d2B1S = evaluateMultiBrushSweep(*plan2B1S, {56, 0, 0}, 1024.0, 8.0);
      CHECK_THAT(d2B1S[0].across, Catch::Matchers::WithinAbs(56.0, 1e-9));
      CHECK_THAT(d2B1S[0].lift, Catch::Matchers::WithinAbs(56.0, 1e-9));
      CHECK_THAT(d2B1S[1].across, Catch::Matchers::WithinAbs(56.0, 1e-9));
      CHECK_THAT(d2B1S[2].across, Catch::Matchers::WithinAbs(56.0, 1e-9));

      // 1 Fold + 1 Bend + 1 Straight (grabbing Bend brush)
      const auto planFbs = resolveMultiBrushSweep({bendB2, foldB, straightB}, {1, 0, 0});
      REQUIRE(planFbs.has_value());
      CHECK(planFbs->mode == MultiSweepGroupMode::Heterogenous);
      CHECK_FALSE(planFbs->brushes[0].straightOnly);
      CHECK_FALSE(planFbs->brushes[1].straightOnly);
      CHECK(planFbs->brushes[2].straightOnly);
      const auto dFbs = evaluateMultiBrushSweep(*planFbs, {32, 0, -8}, 1024.0, 8.0);
      CHECK_THAT(dFbs[0].across, Catch::Matchers::WithinAbs(32.0, 1e-9));
      CHECK_THAT(dFbs[1].across, Catch::Matchers::WithinAbs(32.0, 1e-9));
      CHECK_THAT(dFbs[2].across, Catch::Matchers::WithinAbs(40.0, 1e-9));
      CHECK_THAT(dFbs[2].lift, Catch::Matchers::WithinAbs(32.0, 1e-9));
    }

    // Carbon M1: 5+-vertex (8-sided octagon) 1-edge Straight uses full faceExtent (64), not centroid reach (32)
    {
      const double octFaceExtent = 64.0;
      const double octCentroidReach = 32.0;
      MultiSweepFaceCandidate octTop =
        makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}, octCentroidReach);
      octTop.faceExtent = octFaceExtent;
      octTop.kind = EdgeSweepKind::Dome;
      MultiSweepFaceCandidate octCap =
        makeCand(1u, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}, octCentroidReach);
      octCap.faceExtent = octFaceExtent;
      octCap.kind = EdgeSweepKind::Dome;

      const MultiSweepBrushCandidate octBrush{{-32, 32, 64}, false, {octTop, octCap}};
      const MultiSweepBrushCandidate boxBrush{
        {32, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 64.0),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}, 64.0),
        }};

      const auto planOct = resolveMultiBrushSweep({boxBrush, octBrush}, {1, 0, 0});
      REQUIRE(planOct.has_value());
      CHECK(planOct->mode == MultiSweepGroupMode::Heterogenous);
      CHECK(planOct->brushes[1].straightOnly);
      CHECK_THAT(planOct->brushes[1].faceExtent, Catch::Matchers::WithinAbs(64.0, 1e-9));

      const auto drivesOct = evaluateMultiBrushSweep(*planOct, {64, 0, 0}, 1024.0, 8.0);
      CHECK_THAT(drivesOct[1].across, Catch::Matchers::WithinAbs(64.0, 1e-9));
      CHECK_THAT(drivesOct[1].lift, Catch::Matchers::WithinAbs(64.0, 1e-9));
    }

    // Carbon M2 & L3: b0.fixedFace rejects edge-parallel jitter & NaN; secondary 4-edge Dome & perpendicular Fold stay active
    {
      MultiSweepFaceCandidate foldC0 = makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 32.0);
      foldC0.kind = EdgeSweepKind::Fold;
      const MultiSweepBrushCandidate foldPrimary{{-64, 32, 64}, true, {foldC0}};
      const MultiSweepBrushCandidate bendPeer{
        {64, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 64.0),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}, 64.0),
        }};

      // Edge-parallel jitter and NaN return nullopt instead of locking peer to fallback
      CHECK_FALSE(resolveMultiBrushSweep({foldPrimary, bendPeer}, {0, 1, 0}).has_value());
      const double qnan = std::numeric_limits<double>::quiet_NaN();
      CHECK_FALSE(
        resolveMultiBrushSweep({foldPrimary, bendPeer}, {qnan, 0.0, 0.0}).has_value());

      // Secondary 4-edge Dome whose first-clicked edge is perpendicular to drag stays active
      MultiSweepFaceCandidate domeA = makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 32.0);
      domeA.kind = EdgeSweepKind::Dome;
      MultiSweepFaceCandidate domeB = makeCand(0u, {0, 0, 1}, {0, 1, 0}, {1, 0, 0}, 32.0);
      domeB.kind = EdgeSweepKind::Dome;
      const MultiSweepBrushCandidate domeBrushA{{-64, 32, 64}, true, {domeA}};
      const MultiSweepBrushCandidate domeBrushB{{64, 32, 64}, true, {domeB}};

      const auto planDomes = resolveMultiBrushSweep({domeBrushA, domeBrushB}, {1, 0, 0});
      REQUIRE(planDomes.has_value());
      CHECK(planDomes->mode == MultiSweepGroupMode::Identical);
      const auto drivesDomes = evaluateMultiBrushSweep(*planDomes, {32, 0, 0}, 1024.0, 8.0);
      CHECK_THAT(drivesDomes[0].across, Catch::Matchers::WithinAbs(32.0, 1e-9));
      CHECK_THAT(drivesDomes[1].across, Catch::Matchers::WithinAbs(32.0, 1e-9));

      // Perpendicular secondary 2-edge Fold also stays active via primary drive fallback
      MultiSweepFaceCandidate foldPerp = makeCand(0u, {0, 0, 1}, {0, 1, 0}, {1, 0, 0}, 32.0);
      foldPerp.kind = EdgeSweepKind::Fold;
      const MultiSweepBrushCandidate foldBrushB{{64, 32, 64}, true, {foldPerp}};
      const auto planFolds = resolveMultiBrushSweep({foldPrimary, foldBrushB}, {1, 0, 0});
      REQUIRE(planFolds.has_value());
      const auto drivesFolds = evaluateMultiBrushSweep(*planFolds, {32, 0, 0}, 1024.0, 8.0);
      CHECK_THAT(drivesFolds[0].across, Catch::Matchers::WithinAbs(32.0, 1e-9));
      CHECK_THAT(drivesFolds[1].across, Catch::Matchers::WithinAbs(32.0, 1e-9));
    }

    // Carbon L1: Sub-half-grid bending trim (4u on 16u grid) floors straight strip to 1 grid unit instead of 0
    {
      const MultiSweepBrushCandidate thinTrim{
        {32, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 4.0),
          makeCand(1u, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}, 64.0),
        }};
      const MultiSweepBrushCandidate wideWall{
        {-32, 32, 64},
        false,
        {
          makeCand(0u, {0, 0, 1}, {-1, 0, 0}, {0, 1, 0}, 64.0),
          makeCand(1u, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}, 64.0),
        }};

      const auto planThin = resolveMultiBrushSweep({thinTrim, wideWall}, {1, 0, 0});
      REQUIRE(planThin.has_value());
      CHECK(planThin->mode == MultiSweepGroupMode::Heterogenous);
      const auto drivesThin = evaluateMultiBrushSweep(*planThin, {32, 0, 0}, 1024.0, 16.0);
      CHECK_THAT(drivesThin[1].across, Catch::Matchers::WithinAbs(16.0, 1e-9));
      CHECK_THAT(drivesThin[1].lift, Catch::Matchers::WithinAbs(32.0, 1e-9));
    }
  }
}

TEST_CASE("EdgeSweep.InnerRadiusElbowSegments")
{
  const auto pipeFace = makeRectFace(64.0, 64.0, 64.0);
  const auto input = EdgeSweepInput{pipeFace, vm::vec3d{0, 0, 1}, {0u}, 0u};

  SECTION("elbowSegments == 1 preserves straight vertical riser")
  {
    auto params = EdgeSweepParams{};
    params.across = 64.0;
    params.lift = 128.0; // R = 64, vertExt = 64
    params.steps = 4;
    params.gridSize = 8.0;
    params.elbowSegments = 1;

    const auto res = sweepFaceEdges(input, params);
    REQUIRE(res.is_success());
    const auto& value = res.value();
    CHECK(value.kind == EdgeSweepKind::Bend);
    CHECK_THAT(value.riser, Catch::Matchers::WithinAbs(64.0, 1e-6));
    CHECK_THAT(value.innerRadius, Catch::Matchers::WithinAbs(64.0, 1e-6));
    CHECK(value.brushes.size() == 2u);
  }

  SECTION("elbowSegments >= 2 replaces straight riser with grid-snapped inner-radius elbow")
  {
    auto params = EdgeSweepParams{};
    params.across = 64.0;
    params.lift = 128.0; // R = 64, rInner = 64
    params.steps = 4;
    params.gridSize = 8.0;
    params.elbowSegments = 4;

    const auto res = sweepFaceEdges(input, params);
    REQUIRE(res.is_success());
    const auto& value = res.value();
    CHECK(value.kind == EdgeSweepKind::Bend);
    CHECK_THAT(value.riser, Catch::Matchers::WithinAbs(0.0, 1e-6));
    CHECK_THAT(value.innerRadius, Catch::Matchers::WithinAbs(64.0, 1e-6));
    CHECK_THAT(value.height, Catch::Matchers::WithinAbs(128.0, 1e-6));
    CHECK(value.brushes.size() == 4u);
    CHECK(value.dropped == 0u);

    const auto brushes = checkBrushesCleanAndDisjoint(value);
    REQUIRE(brushes.size() == 4u);
    for (const auto& b : brushes)
    {
      for (const auto& p : b.vertexPositions())
      {
        CHECK(std::abs(p.x() - std::round(p.x() / 8.0) * 8.0) <= 1e-5);
        CHECK(std::abs(p.y() - std::round(p.y() / 8.0) * 8.0) <= 1e-5);
        CHECK(std::abs(p.z() - std::round(p.z() / 8.0) * 8.0) <= 1e-5);
      }
    }
  }

  SECTION("steps > elbowSegments refines outer curve without dropping elbow slices")
  {
    auto params = EdgeSweepParams{};
    params.across = 64.0;
    params.lift = 128.0;
    params.steps = 8;
    params.gridSize = 8.0;
    params.elbowSegments = 2;

    const auto res = sweepFaceEdges(input, params);
    REQUIRE(res.is_success());
    const auto& value = res.value();
    CHECK(value.brushes.size() == 2u);
    CHECK(value.dropped == 0u);
    const auto brushes = checkBrushesCleanAndDisjoint(value);
    REQUIRE(brushes.size() == 2u);
    // Outer refinement adds extra faces beyond a 6-face hexahedron
    CHECK((brushes[0].faceCount() > 6u || brushes[1].faceCount() > 6u));
  }

  SECTION("exit straight run starts past inner-radius elbow exit")
  {
    auto params = EdgeSweepParams{};
    params.across = 160.0; // exit sits at R + rInner = 128 -> 32u straight exit run
    params.lift = 128.0;
    params.steps = 4;
    params.gridSize = 8.0;
    params.elbowSegments = 4;

    const auto res = sweepFaceEdges(input, params);
    REQUIRE(res.is_success());
    const auto& value = res.value();
    CHECK(value.brushes.size() == 5u); // 4 elbow slices + 1 exit straight run
    CHECK_THAT(value.straight, Catch::Matchers::WithinAbs(32.0, 1e-6));
    const auto brushes = checkBrushesCleanAndDisjoint(value);
    REQUIRE(brushes.size() == 5u);
  }
}

} // namespace tb::mdl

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
    CHECK_THAT(value.innerRadius, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(value.straight, Catch::Matchers::WithinAbs(0.0, 1e-9));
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

  SECTION("2. Bend across 96 adds 32-unit straight run in one brush")
  {
    const auto input = EdgeSweepInput{makeSquareFace(), vm::vec3d{0, 0, 1}, {0u}, 0u};
    const auto params = EdgeSweepParams{96.0, 0.0, 4, 0, 0.0};

    const auto res = sweepFaceEdges(input, params);
    REQUIRE(res.is_success());
    const auto& value = res.value();

    CHECK(value.kind == EdgeSweepKind::Bend);
    CHECK_THAT(value.angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(value.straight, Catch::Matchers::WithinAbs(32.0, 1e-9));
    REQUIRE(value.brushes.size() == 1u);

    double maxY = 0.0;
    for (const auto& p : value.brushes.front())
    {
      maxY = std::max(maxY, p.y());
    }
    CHECK_THAT(maxY, Catch::Matchers::WithinAbs(96.0, 1e-9));
    CHECK(containsPoint(value.brushes.front(), vm::vec3d{0.0, 96.0, 128.0}, 1e-9));
    CHECK(containsPoint(value.brushes.front(), vm::vec3d{64.0, 96.0, 128.0}, 1e-9));
    checkAllBrushesValid(value);
  }

  SECTION("3. Bend with lift 16 produces 4 slices and 5 with straight extension")
  {
    const auto input = EdgeSweepInput{makeSquareFace(), vm::vec3d{0, 0, 1}, {0u}, 0u};

    const auto resQuarter = sweepFaceEdges(input, EdgeSweepParams{80.0, 16.0, 4, 0, 0.0});
    REQUIRE(resQuarter.is_success());
    const auto& qVal = resQuarter.value();
    CHECK(qVal.kind == EdgeSweepKind::Bend);
    CHECK_THAT(qVal.innerRadius, Catch::Matchers::WithinAbs(16.0, 1e-9));
    CHECK_THAT(qVal.angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(qVal.straight, Catch::Matchers::WithinAbs(0.0, 1e-9));
    REQUIRE(qVal.brushes.size() == 4u);

    // Consecutive slices must share their common station (all 4 points) exactly.
    for (size_t i = 0u; i + 1u < qVal.brushes.size(); ++i)
    {
      CHECK(qVal.brushes[i].size() == 8u);
      size_t sharedCount = 0u;
      for (const auto& p : qVal.brushes[i])
      {
        if (containsPoint(qVal.brushes[i + 1u], p, 1e-9))
        {
          ++sharedCount;
        }
      }
      CHECK(sharedCount == 4u);
    }
    checkAllBrushesValid(qVal);

    const auto resExtended =
      sweepFaceEdges(input, EdgeSweepParams{112.0, 16.0, 4, 0, 0.0});
    REQUIRE(resExtended.is_success());
    const auto& eVal = resExtended.value();
    CHECK_THAT(eVal.innerRadius, Catch::Matchers::WithinAbs(16.0, 1e-9));
    CHECK_THAT(eVal.straight, Catch::Matchers::WithinAbs(32.0, 1e-9));
    REQUIRE(eVal.brushes.size() == 5u);
    checkAllBrushesValid(eVal);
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
    for (const auto& p : diamondBrushes.front().vertexPositions())
    {
      maxAcross = std::max(maxAcross, vm::dot(p - diamond.front(), inwardA));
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

    // M3 remainder: parallel inner/outer snap steps keep Bend side quads planar when
    // lift > 0 (4 slices x 6 faces = 24 faces, no twisted quad diagonals).
    const auto skewedLift16Res =
      sweepFaceEdges(skewedInput, EdgeSweepParams{80.0, 16.0, 4, 0, 1.0});
    REQUIRE(skewedLift16Res.is_success());
    CHECK(skewedLift16Res.value().kind == EdgeSweepKind::Bend);
    const auto skewedLift16Brushes = checkBrushesCleanAndDisjoint(skewedLift16Res.value());
    CHECK(totalBrushFaceCount(skewedLift16Brushes) == 24u);

    const auto skewedLift32Res =
      sweepFaceEdges(skewedInput, EdgeSweepParams{96.0, 32.0, 4, 0, 1.0});
    REQUIRE(skewedLift32Res.is_success());
    CHECK(skewedLift32Res.value().kind == EdgeSweepKind::Bend);
    const auto skewedLift32Brushes = checkBrushesCleanAndDisjoint(skewedLift32Res.value());
    CHECK(totalBrushFaceCount(skewedLift32Brushes) == 24u);

    const auto hexBottom =
      makeRegularPolygonFace(16, 32.0, -Quarter - Quarter / 8.0, 64.0);

    // N4: Bend stations refused by separation or collapse are counted in result.dropped.
    const std::vector<vm::vec3d> tri{
      vm::vec3d{0.0, 0.0, 64.0},
      vm::vec3d{64.0, 0.0, 64.0},
      vm::vec3d{0.0, 64.0, 64.0},
    };
    const auto triRefusedRes = sweepFaceEdges(
      EdgeSweepInput{tri, vm::vec3d{0, 0, 1}, {1u}, 1u},
      EdgeSweepParams{64.0, 64.0, 4, 0, 64.0});
    REQUIRE(triRefusedRes.is_success());
    CHECK(triRefusedRes.value().dropped > 0u);
    if (!triRefusedRes.value().brushes.empty())
    {
      checkBrushesCleanAndDisjoint(triRefusedRes.value());
    }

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

    // Bend rollNotches at steps = 4: each notch adds one-sixteenth of a turn (Quarter / 4),
    // stops at Quarter without creating a straight run, and rollNotches = 0 matches baseline.
    const double sixteenthTurn = Quarter / 4.0;
    const double baseAcross = 64.0 * (1.0 - std::cos(sixteenthTurn));
    const auto bendNotch0 =
      sweepFaceEdges(sqBend, EdgeSweepParams{baseAcross, 0.0, 4, 0, 0.0});
    const auto bendNotch1 =
      sweepFaceEdges(sqBend, EdgeSweepParams{baseAcross, 0.0, 4, 1, 0.0});
    const auto bendNotch2 =
      sweepFaceEdges(sqBend, EdgeSweepParams{baseAcross, 0.0, 4, 2, 0.0});
    const auto bendNotch4 =
      sweepFaceEdges(sqBend, EdgeSweepParams{baseAcross, 0.0, 4, 4, 0.0});
    REQUIRE(bendNotch0.is_success());
    REQUIRE(bendNotch1.is_success());
    REQUIRE(bendNotch2.is_success());
    REQUIRE(bendNotch4.is_success());

    CHECK_THAT(bendNotch0.value().angle, Catch::Matchers::WithinAbs(sixteenthTurn, 1e-9));
    CHECK_THAT(
      bendNotch1.value().angle, Catch::Matchers::WithinAbs(2.0 * sixteenthTurn, 1e-9));
    CHECK_THAT(
      bendNotch2.value().angle, Catch::Matchers::WithinAbs(3.0 * sixteenthTurn, 1e-9));
    CHECK_THAT(bendNotch4.value().angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(bendNotch4.value().straight, Catch::Matchers::WithinAbs(0.0, 1e-9));
    checkBrushesCleanAndDisjoint(bendNotch0.value());
    checkBrushesCleanAndDisjoint(bendNotch1.value());
    checkBrushesCleanAndDisjoint(bendNotch2.value());
    checkBrushesCleanAndDisjoint(bendNotch4.value());

    // From across = 32 (60 deg), +1 notch reaches 82.5 deg and +2 notches clamps at 90 deg
    // while keeping innerRadius unchanged and straight = 0.
    const double drag60 = 32.0;
    const double angle60 = std::acos(0.5);
    const auto b0 = sweepFaceEdges(sqBend, EdgeSweepParams{drag60, 0.0, 4, 0, 0.0});
    const auto b1 = sweepFaceEdges(sqBend, EdgeSweepParams{drag60, 0.0, 4, 1, 0.0});
    const auto b2 = sweepFaceEdges(sqBend, EdgeSweepParams{drag60, 0.0, 4, 2, 0.0});
    REQUIRE(b0.is_success());
    REQUIRE(b1.is_success());
    REQUIRE(b2.is_success());
    CHECK_THAT(b0.value().angle, Catch::Matchers::WithinAbs(angle60, 1e-9));
    CHECK_THAT(b1.value().angle, Catch::Matchers::WithinAbs(angle60 + sixteenthTurn, 1e-9));
    CHECK_THAT(b2.value().angle, Catch::Matchers::WithinAbs(Quarter, 1e-9));
    CHECK_THAT(b2.value().straight, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(b2.value().innerRadius, Catch::Matchers::WithinAbs(0.0, 1e-9));
  }
}

} // namespace tb::mdl

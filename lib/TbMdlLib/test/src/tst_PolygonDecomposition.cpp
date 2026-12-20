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

#include "mdl/PolygonDecomposition.h"

#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/CatchConfig.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <vector>

namespace tb::mdl
{
namespace
{

double polyArea2D(const std::vector<vm::vec2d>& poly)
{
  double sum = 0.0;
  for (size_t i = 0u; i < poly.size(); ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1u) % poly.size()];
    sum += a.x() * b.y() - b.x() * a.y();
  }
  return sum * 0.5;
}

double totalBrushVolume(const std::vector<Brush>& brushes)
{
  double total = 0.0;
  for (const auto& brush : brushes)
  {
    double v = 0.0;
    for (const auto& face : brush.faces())
    {
      const auto verts = face.vertexPositions();
      if (verts.size() < 3u)
      {
        continue;
      }
      const auto& v0 = verts[0];
      for (size_t i = 1u; i + 1u < verts.size(); ++i)
      {
        v += vm::dot(v0, vm::cross(verts[i], verts[i + 1u])) / 6.0;
      }
    }
    total += std::abs(v);
  }
  return total;
}

} // namespace

TEST_CASE("PolygonDecomposition")
{
  const vm::bbox3d worldBounds{8192.0};

  SECTION("Convex triangle and quad decompose to 1 convex part")
  {
    const std::vector<vm::vec3d> tri{
      {0, 0, 0},
      {64, 0, 0},
      {0, 64, 0},
    };
    const auto triRes = decomposeCoplanarPolygon(tri, {0, 0, 1});
    REQUIRE(triRes.is_success());
    CHECK(triRes.value().isConvex);
    CHECK(triRes.value().convexParts2D.size() == 1u);
    CHECK(polyArea2D(triRes.value().outer2D) == Catch::Approx(2048.0));

    const std::vector<vm::vec3d> quad{
      {0, 0, 0},
      {64, 0, 0},
      {64, 32, 0},
      {0, 32, 0},
    };
    const auto quadRes = decomposeCoplanarPolygon(quad, {0, 0, 1});
    REQUIRE(quadRes.is_success());
    CHECK(quadRes.value().isConvex);
    CHECK(quadRes.value().convexParts2D.size() == 1u);
    CHECK(polyArea2D(quadRes.value().outer2D) == Catch::Approx(2048.0));
  }

  SECTION("L-shape (6 verts) decomposes to 2 convex parts with exact analytic volume")
  {
    // 64x64 square with top-right 32x32 notch removed -> area = 4096 - 1024 = 3072
    const std::vector<vm::vec3d> lShape{
      {0, 0, 0},
      {64, 0, 0},
      {64, 32, 0},
      {32, 32, 0},
      {32, 64, 0},
      {0, 64, 0},
    };
    const auto res = decomposeCoplanarPolygon(lShape, {0, 0, 1});
    REQUIRE(res.is_success());
    const auto& decomp = res.value();
    CHECK_FALSE(decomp.isConvex);
    CHECK(decomp.convexParts2D.size() == 2u);
    CHECK(polyArea2D(decomp.outer2D) == Catch::Approx(3072.0));

    double partsArea = 0.0;
    for (const auto& part : decomp.convexParts2D)
    {
      partsArea += polyArea2D(part);
    }
    CHECK(partsArea == Catch::Approx(3072.0));

    // pointInPolygon2D: notch is outside, both arms are inside
    CHECK_FALSE(pointInPolygon2D(decomp.frame.to2D({48, 48, 0}), decomp.outer2D));
    CHECK(pointInPolygon2D(decomp.frame.to2D({16, 48, 0}), decomp.outer2D));
    CHECK(pointInPolygon2D(decomp.frame.to2D({48, 16, 0}), decomp.outer2D));
    CHECK(pointInPolygon2D(decomp.frame.to2D({16, 16, 0}), decomp.outer2D));

    // Extrude 32 units deep -> analytic volume = 3072 * 32 = 98304
    const auto brushesRes = extrudePolygonToBrushes(
      decomp, 0.0, 32.0, MapFormat::Valve, worldBounds, "stone");
    REQUIRE(brushesRes.is_success());
    REQUIRE(brushesRes.value().size() == 2u);
    CHECK(totalBrushVolume(brushesRes.value()) == Catch::Approx(3072.0 * 32.0).margin(1.0));
  }

  SECTION("T-shape and U-shape decompose cleanly with conserved area and volume")
  {
    // T-shape: 96x32 top bar + 32x64 stem = 3072 + 2048 = 5120
    const std::vector<vm::vec3d> tShape{
      {32, 0, 0},
      {64, 0, 0},
      {64, 64, 0},
      {96, 64, 0},
      {96, 96, 0},
      {0, 96, 0},
      {0, 64, 0},
      {32, 64, 0},
    };
    const auto tRes = decomposeCoplanarPolygon(tShape, {0, 0, 1});
    REQUIRE(tRes.is_success());
    CHECK_FALSE(tRes.value().isConvex);
    CHECK(tRes.value().convexParts2D.size() <= 3u);
    CHECK(polyArea2D(tRes.value().outer2D) == Catch::Approx(5120.0));
    const auto tBrushes = extrudePolygonToBrushes(
      tRes.value(), -16.0, 16.0, MapFormat::Valve, worldBounds, "stone");
    REQUIRE(tBrushes.is_success());
    CHECK(totalBrushVolume(tBrushes.value()) == Catch::Approx(5120.0 * 32.0).margin(1.0));

    // U-shape: 96x96 outer minus 32x64 center slot = 9216 - 2048 = 7168
    const std::vector<vm::vec3d> uShape{
      {0, 0, 0},
      {96, 0, 0},
      {96, 96, 0},
      {64, 96, 0},
      {64, 32, 0},
      {32, 32, 0},
      {32, 96, 0},
      {0, 96, 0},
    };
    const auto uRes = decomposeCoplanarPolygon(uShape, {0, 0, 1});
    REQUIRE(uRes.is_success());
    CHECK_FALSE(uRes.value().isConvex);
    CHECK(uRes.value().convexParts2D.size() <= 3u);
    CHECK_FALSE(pointInPolygon2D(uRes.value().frame.to2D({48, 64, 0}), uRes.value().outer2D));
    CHECK(pointInPolygon2D(uRes.value().frame.to2D({16, 64, 0}), uRes.value().outer2D));
    CHECK(pointInPolygon2D(uRes.value().frame.to2D({80, 64, 0}), uRes.value().outer2D));
    const auto uBrushes = extrudePolygonToBrushes(
      uRes.value(), 0.0, 24.0, MapFormat::Valve, worldBounds, "stone");
    REQUIRE(uBrushes.is_success());
    CHECK(totalBrushVolume(uBrushes.value()) == Catch::Approx(7168.0 * 24.0).margin(1.0));
  }

  SECTION("Tilted 3D plane, CW-to-CCW winding flip, and collinear/duplicate cleanup")
  {
    const vm::vec3d tiltedNormal = vm::normalize(vm::vec3d{1.0, 1.0, 2.0});
    const auto frame = makePolygonPlaneFrame(vm::vec3d{10.0, 20.0, 30.0}, tiltedNormal);

    // Build CW L-shape with collinear midpoints and duplicate vertex on the tilted plane
    const std::vector<vm::vec2d> rawCW{
      {0, 0},
      {0, 0}, // duplicate
      {0, 32}, // collinear midpoint
      {0, 64},
      {32, 64},
      {32, 32},
      {64, 32},
      {64, 0},
      {32, 0}, // collinear midpoint
    };
    std::vector<vm::vec3d> verts3D;
    verts3D.reserve(rawCW.size());
    for (const auto& q : rawCW)
    {
      verts3D.push_back(frame.to3D(q));
    }

    // Passing zero preferredNormal tests Newell normal fallback as well
    const auto res = decomposeCoplanarPolygon(verts3D, {0, 0, 0});
    REQUIRE(res.is_success());
    CHECK(res.value().outer2D.size() == 6u);
    CHECK(polyArea2D(res.value().outer2D) == Catch::Approx(3072.0));
    CHECK(res.value().convexParts2D.size() == 2u);

    const auto brushes = extrudePolygonToBrushes(
      res.value(), -8.0, 8.0, MapFormat::Valve, worldBounds, "stone");
    REQUIRE(brushes.is_success());
    CHECK(totalBrushVolume(brushes.value()) == Catch::Approx(3072.0 * 16.0).margin(2.0));
  }

  SECTION("Self-intersecting bowtie and degenerate polygons are rejected cleanly")
  {
    const std::vector<vm::vec3d> bowtie{
      {0, 0, 0},
      {64, 64, 0},
      {64, 0, 0},
      {0, 64, 0},
    };
    const auto res = decomposeCoplanarPolygon(bowtie, {0, 0, 1});
    CHECK(res.is_error());

    const std::vector<vm::vec2d> bowtie2D{{0, 0}, {64, 64}, {64, 0}, {0, 64}};
    CHECK(polygonSelfIntersects2D(bowtie2D));

    const std::vector<vm::vec3d> lineOnly{{0, 0, 0}, {32, 0, 0}, {64, 0, 0}};
    CHECK(decomposeCoplanarPolygon(lineOnly, {0, 0, 1}).is_error());
  }

  SECTION("Concave polygon with reflex vertex on candidate diagonal decomposes cleanly without overlap")
  {
    // Reflex vertex (32, 32) lies directly on the diagonal between (0, 0) and (64, 64)
    const std::vector<vm::vec3d> chevron{
      {0, 0, 0},
      {64, 0, 0},
      {64, 64, 0},
      {32, 32, 0}, // reflex vertex on diagonal (0,0)-(64,64)
      {0, 64, 0},
    };
    const auto res = decomposeCoplanarPolygon(chevron, {0, 0, 1});
    REQUIRE(res.is_success());
    CHECK_FALSE(res.value().isConvex);
    CHECK(res.value().convexParts2D.size() >= 2u);

    // Expected area: 64*64 square (4096) minus upper triangle of base 64 height 32 (1024) = 3072
    const double outerArea = polyArea2D(res.value().outer2D);
    CHECK(outerArea == Catch::Approx(3072.0));

    double sumPartArea = 0.0;
    for (const auto& part : res.value().convexParts2D)
    {
      const double a = polyArea2D(part);
      CHECK(a > 0.0);
      sumPartArea += a;
    }
    CHECK(sumPartArea == Catch::Approx(outerArea));

    const auto brushes = extrudePolygonToBrushes(
      res.value(), 0.0, 16.0, MapFormat::Valve, worldBounds, "stone");
    REQUIRE(brushes.is_success());
    CHECK(totalBrushVolume(brushes.value()) == Catch::Approx(3072.0 * 16.0).margin(1.0));
  }
}

} // namespace tb::mdl

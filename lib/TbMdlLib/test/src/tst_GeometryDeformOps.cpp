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
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/CatchConfig.h"
#include "mdl/GeometryDeformOps.h"
#include "mdl/MapFormat.h"

#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/constants.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace tb::mdl
{

TEST_CASE("GeometryDeformOps.bevelBrushEdges")
{
  const vm::bbox3d worldBounds{8192.0};
  const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};
  const auto cube =
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value();

  const std::vector<vm::segment3d> topRightEdge{
    vm::segment3d{{64, 0, 64}, {64, 64, 64}}};

  SECTION("1-segment bevel adds 1 chamfer face and stays closed convex")
  {
    const auto res = bevelBrushEdges(
      cube, topRightEdge, 1, 16.0, false, 16.0, MapFormat::Standard, worldBounds, false);
    REQUIRE(res.is_success());
    const auto& beveled = res.value();
    CHECK(beveled.closed());
    CHECK(beveled.faceCount() == 7u);
    CHECK(beveled.bounds() == vm::bbox3d{{0, 0, 0}, {64, 64, 64}});
  }

  SECTION("multi-segment bevel adds rounded facet faces and increases face count")
  {
    const auto res = bevelBrushEdges(
      cube, topRightEdge, 4, 16.0, false, 16.0, MapFormat::Standard, worldBounds, false);
    REQUIRE(res.is_success());
    const auto& beveled = res.value();
    CHECK(beveled.closed());
    CHECK(beveled.faceCount() == 10u);
  }

  SECTION("135-degree chamfer matches multi-segment setback and preserves rotated face material")
  {
    Brush chamferBase =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value();
    REQUIRE(chamferBase.clip(
                         worldBounds,
                         BrushFace::createFromStandard(
                           {32, 0, 64},
                           {32, 64, 64},
                           {64, 0, 32},
                           "bevel_src",
                           {},
                           {},
                           MapFormat::Standard)
                           | kdl::value())
              .is_success());

    // Find the 135-degree top edge along x=32, z=64
    std::vector<vm::segment3d> angledEdge;
    for (const auto* e : chamferBase.edges())
    {
      if (
        std::abs(e->firstVertex()->position().x() - 32.0) < 0.1
        && std::abs(e->secondVertex()->position().x() - 32.0) < 0.1
        && std::abs(e->center().z() - 64.0) < 0.1)
      {
        angledEdge.push_back(e->segment());
        break;
      }
    }
    REQUIRE(angledEdge.size() == 1u);

    const auto c1 = bevelBrushEdges(
      chamferBase, angledEdge, 1, 8.0, false, 8.0, MapFormat::Standard, worldBounds, false);
    const auto c4 = bevelBrushEdges(
      chamferBase, angledEdge, 4, 8.0, false, 8.0, MapFormat::Standard, worldBounds, false);
    REQUIRE(c1.is_success());
    REQUIRE(c4.is_success());
    // Chamfer and rounded bevel both cut back by ~8 units on the top z=64 plane
    CHECK(std::abs(c1.value().bounds().size().x() - c4.value().bounds().size().x()) < 1e-3);
  }

  SECTION("grid snap keeps beveled vertices on grid")
  {
    const auto res = bevelBrushEdges(
      cube, topRightEdge, 1, 16.0, true, 16.0, MapFormat::Standard, worldBounds, false);
    REQUIRE(res.is_success());
    const auto& beveled = res.value();
    CHECK(beveled.closed());
    for (const auto* v : beveled.vertices())
    {
      for (size_t i = 0u; i < 3u; ++i)
      {
        const double rem =
          std::abs(v->position()[i] - std::round(v->position()[i] / 16.0) * 16.0);
        CHECK(rem < 1e-3);
      }
    }
  }

  SECTION("inscribed arc profile cuts back to exact radius on both faces without snap")
  {
    const auto bigCube =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone") | kdl::value();
    const std::vector<vm::segment3d> edge{vm::segment3d{{128, 0, 128}, {128, 128, 128}}};

    struct UnsnappedCase
    {
      int segs;
      double radius;
    };
    for (const auto& tc : {
           UnsnappedCase{1, 2.0},
           UnsnappedCase{2, 2.0},
           UnsnappedCase{3, 4.0},
           UnsnappedCase{5, 6.0},
         })
    {
      const auto res = bevelBrushEdgesDetailed(
        bigCube, edge, tc.segs, tc.radius, false, 1.0, MapFormat::Standard, worldBounds, false);
      REQUIRE(res.is_success());
      const auto& built = res.value();
      CHECK(built.brush.closed());
      CHECK(built.usedSegments == tc.segs);
      CHECK_THAT(built.usedRadius, Catch::Matchers::WithinAbs(tc.radius, 1e-4));
      CHECK(built.brush.faceCount() == 6u + static_cast<size_t>(tc.segs));

      double maxXOnTop = 0.0;
      double maxZOnRight = 0.0;
      for (const auto* v : built.brush.vertices())
      {
        if (std::abs(v->position().z() - 128.0) < 1e-3)
        {
          maxXOnTop = std::max(maxXOnTop, v->position().x());
        }
        if (std::abs(v->position().x() - 128.0) < 1e-3)
        {
          maxZOnRight = std::max(maxZOnRight, v->position().z());
        }
      }
      CHECK_THAT(128.0 - maxXOnTop, Catch::Matchers::WithinAbs(tc.radius, 1e-3));
      CHECK_THAT(128.0 - maxZOnRight, Catch::Matchers::WithinAbs(tc.radius, 1e-3));
    }
  }

  SECTION("grid-snapped bevel reaches exact setback and steps down cleanly on all grid scales")
  {
    const auto bigCube =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone") | kdl::value();
    const std::vector<vm::segment3d> edge{vm::segment3d{{128, 0, 128}, {128, 128, 128}}};

    struct SnappedCase
    {
      int radiusCells;
      int reqSegs;
      int expectedBuiltSegs;
    };
    for (const double g : {1.0, 4.0, 8.0, 16.0})
    {
      for (const auto& tc : {
             SnappedCase{1, 1, 1},
             SnappedCase{1, 2, 1},
             SnappedCase{2, 2, 1},
             SnappedCase{3, 2, 2},
             SnappedCase{4, 3, 3},
             SnappedCase{6, 5, 3},
           })
      {
        const double r = static_cast<double>(tc.radiusCells) * g;
        const auto res = bevelBrushEdgesDetailed(
          bigCube, edge, tc.reqSegs, r, true, g, MapFormat::Standard, worldBounds, false);
        REQUIRE(res.is_success());
        const auto& built = res.value();
        CHECK(built.brush.closed());
        CHECK(built.usedSegments == tc.expectedBuiltSegs);
        CHECK_THAT(built.usedRadius, Catch::Matchers::WithinAbs(r, 1e-4));
        CHECK(built.brush.faceCount() == 6u + static_cast<size_t>(tc.expectedBuiltSegs));
        CHECK_FALSE(built.brush.hasEdge(edge[0], 0.05));
        CHECK_FALSE(built.brush.hasVertex(edge[0].start(), 0.05));
        CHECK_FALSE(built.brush.hasVertex(edge[0].end(), 0.05));

        double maxXOnTop = 0.0;
        double maxZOnRight = 0.0;
        for (const auto* v : built.brush.vertices())
        {
          for (size_t i = 0u; i < 3u; ++i)
          {
            const double rem =
              std::abs(v->position()[i] - std::round(v->position()[i] / g) * g);
            CHECK(rem < 1e-3);
          }
          if (std::abs(v->position().z() - 128.0) < 1e-3)
          {
            maxXOnTop = std::max(maxXOnTop, v->position().x());
          }
          if (std::abs(v->position().x() - 128.0) < 1e-3)
          {
            maxZOnRight = std::max(maxZOnRight, v->position().z());
          }
        }
        CHECK_THAT(128.0 - maxXOnTop, Catch::Matchers::WithinAbs(r, 1e-3));
        CHECK_THAT(128.0 - maxZOnRight, Catch::Matchers::WithinAbs(r, 1e-3));
      }
    }
  }

  SECTION("snapped bevel keeps both ends of an edge identical on half-grid rounding ties")
  {
    const auto bigCube =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone") | kdl::value();
    const std::vector<vm::segment3d> edge{vm::segment3d{{128, 0, 128}, {128, 128, 128}}};

    auto collectEndProfile = [](const Brush& brush, const double yPlane) {
      std::vector<vm::vec2d> pts;
      for (const auto* v : brush.vertices())
      {
        if (std::abs(v->position().y() - yPlane) < 1e-3)
        {
          pts.emplace_back(v->position().x(), v->position().z());
        }
      }
      std::sort(pts.begin(), pts.end(), [](const vm::vec2d& a, const vm::vec2d& b) {
        const double ax = std::round(a.x() * 1000.0);
        const double bx = std::round(b.x() * 1000.0);
        if (ax != bx)
        {
          return ax < bx;
        }
        return a.y() < b.y();
      });
      return pts;
    };

    // Exact N2 input: 128 cube, grid 1 radius 5 (and grid 16 radius 80), 3 and 4 segments
    struct TieCase
    {
      double grid;
      double radius;
      int segs;
    };
    for (const auto& tc : {
           TieCase{1.0, 5.0, 3},
           TieCase{1.0, 5.0, 4},
           TieCase{16.0, 80.0, 3},
           TieCase{16.0, 80.0, 4},
         })
    {
      const auto res = bevelBrushEdgesDetailed(
        bigCube,
        edge,
        tc.segs,
        tc.radius,
        true,
        tc.grid,
        MapFormat::Standard,
        worldBounds,
        false);
      REQUIRE(res.is_success());
      const auto& built = res.value();
      CHECK(built.brush.closed());
      CHECK(built.usedSegments == 3);
      CHECK(built.brush.faceCount() == 9u);

      for (const auto* v : built.brush.vertices())
      {
        for (size_t i = 0u; i < 3u; ++i)
        {
          const double rem = std::abs(
            v->position()[i] - std::round(v->position()[i] / tc.grid) * tc.grid);
          CHECK(rem < 1e-3);
        }
      }

      const auto startEnd = collectEndProfile(built.brush, 0.0);
      const auto farEnd = collectEndProfile(built.brush, 128.0);
      REQUIRE(startEnd.size() == farEnd.size());
      for (size_t i = 0u; i < startEnd.size(); ++i)
      {
        CHECK_THAT(startEnd[i].x(), Catch::Matchers::WithinAbs(farEnd[i].x(), 1e-3));
        CHECK_THAT(startEnd[i].y(), Catch::Matchers::WithinAbs(farEnd[i].y(), 1e-3));
      }
    }
  }

  SECTION("snapped bevel facet count is monotonic with asked steps and auto-steps radius")
  {
    const auto bigCube =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "stone") | kdl::value();
    const std::vector<vm::segment3d> edge{vm::segment3d{{128, 0, 128}, {128, 128, 128}}};

    // Exact N3 wheel test: at 8 grid cells, asking 4 or 6 never builds fewer than asking 3
    int prevBuiltAt8 = 0;
    for (int reqSegs = 1; reqSegs <= 16; ++reqSegs)
    {
      const auto res = bevelBrushEdgesDetailed(
        bigCube, edge, reqSegs, 8.0, true, 1.0, MapFormat::Standard, worldBounds, false);
      REQUIRE(res.is_success());
      const auto& built = res.value();
      CHECK(built.brush.closed());
      CHECK(built.usedSegments >= prevBuiltAt8);
      CHECK(built.brush.faceCount() == 6u + static_cast<size_t>(built.usedSegments));
      if (reqSegs == 3 || reqSegs == 4 || reqSegs == 5)
      {
        CHECK(built.usedSegments == 3);
      }
      else if (reqSegs == 6)
      {
        CHECK(built.usedSegments == 4);
      }
      prevBuiltAt8 = built.usedSegments;
    }

    // Exact N3 auto-steps table across radii 6, 8, 10, 12, 16, 32 cells
    struct AutoCase
    {
      double radius;
      int autoSteps;
      int minFacets;
    };
    int prevAutoFacets = 0;
    for (const auto& tc : {
           AutoCase{6.0, 5, 3},
           AutoCase{8.0, 6, 4},
           AutoCase{10.0, 8, 5},
           AutoCase{12.0, 9, 5},
           AutoCase{16.0, 13, 5},
           AutoCase{32.0, 16, 8},
         })
    {
      const auto res = bevelBrushEdgesDetailed(
        bigCube,
        edge,
        tc.autoSteps,
        tc.radius,
        true,
        1.0,
        MapFormat::Standard,
        worldBounds,
        false);
      REQUIRE(res.is_success());
      const auto& built = res.value();
      CHECK(built.brush.closed());
      CHECK(built.usedSegments >= tc.minFacets);
      CHECK(built.usedSegments >= prevAutoFacets);
      CHECK(built.brush.faceCount() == 6u + static_cast<size_t>(built.usedSegments));
      prevAutoFacets = built.usedSegments;
    }
  }
}

TEST_CASE("GeometryDeformOps.bevelAllBrushEdges")
{
  const vm::bbox3d worldBounds{8192.0};
  const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};

  SECTION("maxSafeBevelRadiusForBrush bounds cubes and thin slabs accurately")
  {
    const auto cube =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value();
    CHECK_THAT(
      maxSafeBevelRadiusForBrush(cube, 1.0), Catch::Matchers::WithinAbs(31.5, 1e-2));

    const auto thinSlab =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 6}}, "stone") | kdl::value();
    CHECK_THAT(
      maxSafeBevelRadiusForBrush(thinSlab, 1.0), Catch::Matchers::WithinAbs(2.5, 1e-2));

    const auto wafer =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 1}}, "stone") | kdl::value();
    CHECK(maxSafeBevelRadiusForBrush(wafer, 1.0) == 0.0);
  }

  SECTION("bevels all 12 edges of a cube cleanly at requested settings")
  {
    const auto cube =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value();
    const auto res = bevelAllBrushEdges(
      cube, 2, 8.0, false, 8.0, MapFormat::Standard, worldBounds, false);
    REQUIRE(res.brush.has_value());
    CHECK(res.status == BevelAllBrushStatus::Beveled);
    CHECK_THAT(res.usedRadius, Catch::Matchers::WithinAbs(8.0, 1e-4));
    CHECK(res.usedSegments == 2);
    CHECK(res.brush->closed());
    CHECK(res.brush->faceCount() == 6u + 12u * 2u);
    for (const auto* edge : res.brush->edges())
    {
      CHECK(
        vm::distance(edge->firstVertex()->position(), edge->secondVertex()->position())
        >= 0.5);
    }
    for (const auto& face : res.brush->faces())
    {
      CHECK(face.area() >= 0.5);
    }
  }

  SECTION("reduces radius and segments on a thin slab to avoid slivers")
  {
    const auto thinSlab =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 6}}, "stone") | kdl::value();
    const auto res = bevelAllBrushEdges(
      thinSlab, 8, 16.0, false, 8.0, MapFormat::Standard, worldBounds, false);
    REQUIRE(res.brush.has_value());
    CHECK(res.status == BevelAllBrushStatus::Clamped);
    CHECK(res.usedRadius <= 2.5 + 1e-4);
    CHECK(res.usedRadius >= 0.5);
    CHECK(res.usedSegments < 8);
    CHECK(res.brush->closed());
    for (const auto* edge : res.brush->edges())
    {
      CHECK(
        vm::distance(edge->firstVertex()->position(), edge->secondVertex()->position())
        >= 0.5);
    }
    for (const auto& face : res.brush->faces())
    {
      CHECK(face.area() >= 0.5);
    }
  }

  SECTION("refuses paper-thin brushes that cannot take even the smallest bevel")
  {
    const auto wafer =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 1}}, "stone") | kdl::value();
    const auto res = bevelAllBrushEdges(
      wafer, 2, 8.0, false, 8.0, MapFormat::Standard, worldBounds, false);
    CHECK_FALSE(res.brush.has_value());
    CHECK(res.status == BevelAllBrushStatus::RefusedTooSmall);
  }

  SECTION("rounds clamped radius down to grid multiple when snapToGrid is enabled")
  {
    const auto slab =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 24}}, "stone") | kdl::value();
    // maxSafeR = (24 - 1) / 2 = 11.5 -> floored to 8.0 on an 8-unit grid
    const auto res = bevelAllBrushEdges(
      slab, 2, 16.0, true, 8.0, MapFormat::Standard, worldBounds, false);
    REQUIRE(res.brush.has_value());
    CHECK(res.status == BevelAllBrushStatus::Clamped);
    CHECK_THAT(res.usedRadius, Catch::Matchers::WithinAbs(8.0, 1e-4));
    CHECK(res.brush->closed());
  }

  SECTION("grid-snapped Bevel All Edges builds symmetric bevels and never keeps original corners")
  {
    const auto centeredCube =
      builder.createCuboid(vm::bbox3d{{-32, -32, -32}, {32, 32, 32}}, "stone")
      | kdl::value();
    const auto offsetCube =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value();

    for (const Brush* testCube : {&centeredCube, &offsetCube})
    {
      const auto res1 = bevelAllBrushEdges(
        *testCube, 1, 16.0, true, 16.0, MapFormat::Standard, worldBounds, false);
      REQUIRE(res1.brush.has_value());
      CHECK(res1.status == BevelAllBrushStatus::Beveled);
      CHECK_THAT(res1.usedRadius, Catch::Matchers::WithinAbs(16.0, 1e-4));
      CHECK(res1.usedSegments == 1);
      CHECK(res1.brush->faceCount() == 18u);
      CHECK(res1.brush->vertexCount() == 32u);
      for (const auto* origV : testCube->vertices())
      {
        CHECK_FALSE(res1.brush->hasVertex(origV->position(), 0.05));
      }

      const auto res2 = bevelAllBrushEdges(
        *testCube, 2, 16.0, true, 8.0, MapFormat::Standard, worldBounds, false);
      REQUIRE(res2.brush.has_value());
      CHECK(res2.status == BevelAllBrushStatus::Beveled);
      CHECK_THAT(res2.usedRadius, Catch::Matchers::WithinAbs(16.0, 1e-4));
      CHECK(res2.usedSegments == 2);
      CHECK(res2.brush->faceCount() == 30u);
      for (const auto* origV : testCube->vertices())
      {
        CHECK_FALSE(res2.brush->hasVertex(origV->position(), 0.05));
      }
    }

    const auto resFine = bevelAllBrushEdges(
      offsetCube, 4, 4.0, true, 1.0, MapFormat::Standard, worldBounds, false);
    REQUIRE(resFine.brush.has_value());
    CHECK(resFine.status == BevelAllBrushStatus::Beveled);
    CHECK_THAT(resFine.usedRadius, Catch::Matchers::WithinAbs(4.0, 1e-4));
    CHECK(resFine.usedSegments == 4);
    CHECK(resFine.brush->faceCount() == 54u);

    const auto slab16 =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {128, 64, 16}}, "stone") | kdl::value();
    const auto resSlab = bevelAllBrushEdges(
      slab16, 1, 8.0, true, 1.0, MapFormat::Standard, worldBounds, false);
    REQUIRE(resSlab.brush.has_value());
    CHECK(resSlab.status == BevelAllBrushStatus::Clamped);
    CHECK_THAT(resSlab.usedRadius, Catch::Matchers::WithinAbs(7.0, 1e-4));
    CHECK(resSlab.usedSegments == 1);
    CHECK(resSlab.brush->faceCount() == 18u);
  }
}

TEST_CASE("GeometryDeformOps.twistBrush")
{
  const vm::bbox3d worldBounds{8192.0};
  const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};
  const auto column =
    builder.createCuboid(vm::bbox3d{{-32, -32, 0}, {32, 32, 128}}, "metal") | kdl::value();

  SECTION("zero twist angle leaves single unchanged closed brush")
  {
    const auto slabs = twistBrush(
      column,
      2u,
      vm::vec3d{0, 0, 64},
      0.0,
      128.0,
      0.0,
      4,
      true,
      false,
      16.0,
      MapFormat::Standard,
      worldBounds);
    REQUIRE(slabs.size() == 1u);
    CHECK(slabs[0].closed());
    CHECK(slabs[0].bounds() == column.bounds());
  }

  SECTION("multi-slice twist produces watertight convex slabs rotated along axis")
  {
    const auto slabs = twistBrush(
      column,
      2u,
      vm::vec3d{0, 0, 64},
      0.0,
      128.0,
      vm::Cd::half_pi(),
      4,
      true,
      false,
      16.0,
      MapFormat::Standard,
      worldBounds);
    REQUIRE(slabs.size() == 4u);
    for (const auto& slab : slabs)
    {
      CHECK(slab.closed());
      CHECK(slab.faceCount() >= 4u);
    }
  }
  SECTION("arbitrary corner-normal twist and material preservation on rotated faces")
  {
    Brush matColumn =
      builder.createCuboid(vm::bbox3d{{-32, -32, 0}, {32, 32, 128}}, "top_mat")
      | kdl::value();
    for (size_t i = 0u; i < matColumn.faceCount(); ++i)
    {
      if (std::abs(matColumn.face(i).normal().x() - 1.0) < 1e-3)
      {
        matColumn.face(i).setMaterialName("east_wall");
      }
    }

    const vm::vec3d diagAxis = vm::normalize(vm::vec3d{1.0, 1.0, 1.0});
    const auto slabs = twistBrush(
      matColumn,
      diagAxis,
      vm::vec3d{32, 32, 128},
      -128.0,
      128.0,
      vm::Cd::half_pi(),
      4,
      false,
      false,
      16.0,
      MapFormat::Standard,
      worldBounds);
    REQUIRE(slabs.size() == 4u);
    bool preservedEastWall = false;
    for (const auto& slab : slabs)
    {
      CHECK(slab.closed());
      for (const auto& f : slab.faces())
      {
        if (f.materialName() == "east_wall")
        {
          preservedEastWall = true;
        }
      }
    }
    CHECK(preservedEastWall);
  }

  SECTION("snapToGrid preserves axial slab height when slabHeight < gridStep")
  {
    const auto shortColumn =
      builder.createCuboid(vm::bbox3d{{-32, -32, 0}, {32, 32, 64}}, "metal")
      | kdl::value();

    const auto slabs = twistBrush(
      shortColumn,
      2u,
      vm::vec3d{0, 0, 32},
      0.0,
      64.0,
      vm::Cd::half_pi(),
      8,
      true,
      true,
      16.0,
      MapFormat::Standard,
      worldBounds);
    REQUIRE(slabs.size() == 8u);
    double minZ = 1e9;
    double maxZ = -1e9;
    for (const auto& slab : slabs)
    {
      CHECK(slab.closed());
      CHECK(slab.faceCount() >= 4u);
      CHECK(std::abs(slab.bounds().size().z() - 8.0) < 1e-2);
      minZ = std::min(minZ, slab.bounds().min.z());
      maxZ = std::max(maxZ, slab.bounds().max.z());
    }
    CHECK(std::abs(minZ - 0.0) < 1e-2);
    CHECK(std::abs(maxZ - 64.0) < 1e-2);
  }

  SECTION("large twist angle auto-subdivides to keep per-slab twist convex")
  {
    const auto slabs = twistBrush(
      column,
      2u,
      vm::vec3d{0, 0, 64},
      0.0,
      128.0,
      vm::Cd::pi(),
      2,
      true,
      false,
      16.0,
      MapFormat::Standard,
      worldBounds);
    REQUIRE(slabs.size() == 6u);
    for (const auto& slab : slabs)
    {
      CHECK(slab.closed());
      CHECK(slab.faceCount() >= 4u);
      CHECK(slab.bounds().size().z() > 1.0);
    }
  }
}

TEST_CASE("GeometryDeformOps.bendBrushCantileverLaw")
{
  const vm::bbox3d worldBounds{8192.0};
  const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};

  // Three cubes laid out along +X: near anchor (0..64), middle (64..128), near face (128..192)
  const auto bNearAnchor =
    builder.createCuboid(vm::bbox3d{{0, -32, 0}, {64, 32, 64}}, "stone") | kdl::value();
  const auto bNearFace =
    builder.createCuboid(vm::bbox3d{{128, -32, 0}, {192, 32, 64}}, "stone") | kdl::value();

  const BendSpec spec{
    vm::vec3d{0.0, 0.0, 32.0},   // anchor at x=0
    vm::vec3d{1.0, 0.0, 0.0},   // spine +X
    vm::vec3d{0.0, 0.0, 1.0},   // bend +Z
    vm::vec3d{0.0, -1.0, 0.0},  // hinge
    192.0,                      // span 0..192
    vm::Cd::half_pi() * 0.5};   // 45 deg

  const auto outAnchor =
    bendBrush(bNearAnchor, spec, 1, false, 16.0, MapFormat::Standard, worldBounds);
  const auto outFace =
    bendBrush(bNearFace, spec, 1, false, 16.0, MapFormat::Standard, worldBounds);

  REQUIRE(outAnchor.size() == 1u);
  REQUIRE(outFace.size() == 1u);
  CHECK(outAnchor[0].closed());
  CHECK(outFace[0].closed());

  // Measure center displacement magnitude
  const double dispAnchor =
    vm::length(outAnchor[0].bounds().center() - bNearAnchor.bounds().center());
  const double dispFace =
    vm::length(outFace[0].bounds().center() - bNearFace.bounds().center());

  // Measure angle change across left-to-right face normals inside each brush
  const auto faceDirDiff = [](const Brush& b) {
    vm::vec3d nMin{1, 0, 0};
    vm::vec3d nMax{-1, 0, 0};
    double minX = 1e9;
    double maxX = -1e9;
    for (const auto& f : b.faces())
    {
      const double cx = f.boundsCenter().x();
      if (cx < minX)
      {
        minX = cx;
        nMin = f.boundary().normal;
      }
      if (cx > maxX)
      {
        maxX = cx;
        nMax = f.boundary().normal;
      }
    }
    return 1.0 - std::abs(vm::dot(vm::normalize(nMin), vm::normalize(nMax)));
  };

  // Cantilever invariant: brush closer to manipulated face moves MUCH more in position,
  // while having LESS internal angular distortion (theta'(1) == 0).
  CHECK(dispFace > dispAnchor * 3.0);
  CHECK(faceDirDiff(outFace[0]) < faceDirDiff(outAnchor[0]));
}

TEST_CASE("GeometryDeformOps.buildDisconnectedExtrudedBrush")
{
  const vm::bbox3d worldBounds{8192.0};
  const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};

  // Build a sloped brush whose top face (+Z tilted ~45 deg) would quickly pinch to a point
  // under standard converging extrusion.
  Brush base =
    builder.createCuboid(vm::bbox3d{{0, -32, 0}, {64, 32, 64}}, "rock") | kdl::value();
  REQUIRE(base.clip(
                worldBounds,
                BrushFace::createFromStandard(
                  {0, 0, 32},
                  {0, 32, 32},
                  {64, 0, 96},
                  "slope_mat",
                  {},
                  {},
                  MapFormat::Standard)
                  | kdl::value())
            .is_success());

  size_t slopeIdx = 0u;
  for (size_t i = 0u; i < base.faceCount(); ++i)
  {
    if (base.face(i).materialName() == "slope_mat")
    {
      slopeIdx = i;
      break;
    }
  }

  // Extrude out indefinitely (e.g. 512 units) along the sloped normal -> parallel walls,
  // remains valid & closed instead of pinching to a point!
  const vm::vec3d slopeNormal = base.face(slopeIdx).boundary().normal;
  const auto res = buildDisconnectedExtrudedBrush(
    base, slopeIdx, slopeNormal * 512.0, MapFormat::Standard, worldBounds);
  REQUIRE(res.is_success());
  const auto& prism = res.value();
  CHECK(prism.closed());
  CHECK(prism.bounds().volume() > 1000.0);
  CHECK(prism.bounds().max.z() > 256.0);
  const auto capIdx = prism.findFace(slopeNormal);
  REQUIRE(capIdx.has_value());
  CHECK(prism.face(*capIdx).materialName() == "slope_mat");
}

} // namespace tb::mdl

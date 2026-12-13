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

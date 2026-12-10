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

#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/CatchConfig.h"
#include "mdl/MapFormat.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/PatchNode.h"
#include "mdl/PatchPrimitives.h"

#include "kd/result.h"

#include "vm/approx.h"
#include "vm/bbox.h"
#include "vm/constants.h"
#include "vm/ray.h"
#include "vm/vec.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <vector>

namespace tb::mdl
{
namespace
{

BezierPatch makeFlatPatch(
  const vm::vec3d& origin, const double width, const double depth, const std::string& mat = "flat")
{
  std::vector<BezierPatch::Point> cps;
  cps.reserve(9u);
  for (size_t r = 0u; r < 3u; ++r)
  {
    for (size_t c = 0u; c < 3u; ++c)
    {
      const double u = static_cast<double>(c) * 0.5;
      const double v = static_cast<double>(r) * 0.5;
      cps.emplace_back(
        origin.x() + u * width,
        origin.y() + (1.0 - v) * depth,
        origin.z(),
        u,
        v);
    }
  }
  return BezierPatch{3u, 3u, std::move(cps), mat};
}

} // namespace

TEST_CASE("PatchGeometryOps.openPatchOuterEdgesAndExtrude")
{
  const vm::bbox3d worldBounds{8192.0};
  const auto patch = makeFlatPatch({0, 0, 0}, 64.0, 64.0);
  const auto patchNode = PatchNode{patch};

  const auto outerEdges = openPatchOuterEdges(patchNode);
  CHECK(outerEdges.size() == 4u);

  // Extrude right edge (+X) outward by +32 units -> column count increases 3 -> 5
  const auto extrudedRes =
    extrudePatchOuterEdge(patch, PatchEdgeSide::Right, 32.0, true, 16.0, worldBounds);
  REQUIRE(extrudedRes.is_success());
  const auto& extruded = extrudedRes.value();
  CHECK(extruded.pointRowCount() == 3u);
  CHECK(extruded.pointColumnCount() == 5u);
  CHECK(extruded.bounds().max.x() == vm::approx{96.0});

  // Middle Bezier handle stays colinear between original edge and snapped outer edge
  const auto midPos = extruded.controlPoint(0u, 3u).xyz();
  const auto outerPos = extruded.controlPoint(0u, 4u).xyz();
  CHECK(midPos.x() == vm::approx{(64.0 + outerPos.x()) * 0.5});

  // Negative distance and zero-length grid collapse are rejected cleanly
  CHECK(extrudePatchOuterEdge(patch, PatchEdgeSide::Right, -16.0, false, 16.0, worldBounds)
          .is_error());
  CHECK(extrudePatchOuterEdge(patch, PatchEdgeSide::Right, 2.0, true, 16.0, worldBounds)
          .is_error());
}

TEST_CASE("PatchGeometryOps.pickPatchSurfaceClosest")
{
  // Folded U-shaped patch in Z (front sheet at z=64, back sheet at z=0)
  std::vector<BezierPatch::Point> cps;
  for (size_t r = 0u; r < 3u; ++r)
  {
    const double zVals[3] = {0.0, 64.0, 64.0};
    for (size_t c = 0u; c < 3u; ++c)
    {
      cps.emplace_back(
        static_cast<double>(c) * 32.0,
        static_cast<double>(r) * 32.0,
        zVals[r],
        0.0,
        0.0);
    }
  }
  const auto patchNode = PatchNode{BezierPatch{3u, 3u, std::move(cps), "fold"}};
  const vm::ray3d ray{vm::vec3d{32.0, 32.0, 128.0}, vm::vec3d{0.0, 0.0, -1.0}};

  const auto hit = pickPatchSurfaceClosest(patchNode, ray);
  REQUIRE(hit.has_value());
  CHECK(hit->hitPoint.z() > 16.0);
}

TEST_CASE("PatchGeometryOps.bevelTwistBendAndInset")
{
  const vm::bbox3d worldBounds{8192.0};
  const auto patch = makeFlatPatch({0, 0, 0}, 64.0, 64.0);

  SECTION("bevelPatchEdge expands edge into rounded strip")
  {
    const auto res =
      bevelPatchEdge(patch, PatchEdgeSide::Right, 2, 16.0, false, 16.0, worldBounds);
    REQUIRE(res.is_success());
    CHECK(res.value().pointColumnCount() > patch.pointColumnCount());
  }

  SECTION("twistPatch twists control points cleanly")
  {
    const auto res = twistPatch(
      patch, 0u, vm::vec3d{32, 32, 0}, 0.0, 64.0, vm::Cd::half_pi(), true, false, 16.0, worldBounds);
    REQUIRE(res.is_success());
    bool anyMovedZ = false;
    for (const auto& cp : res.value().controlPoints())
    {
      if (std::abs(cp.z()) > 1.0)
      {
        anyMovedZ = true;
      }
    }
    CHECK(anyMovedZ);
  }

  SECTION("bendPatch deforms along cantilever arc")
  {
    const BendSpec spec{
      vm::vec3d{0, 32, 0},
      vm::vec3d{1, 0, 0},
      vm::vec3d{0, 0, 1},
      vm::vec3d{0, -1, 0},
      64.0,
      vm::Cd::half_pi() * 0.5};
    const auto res = bendPatch(patch, spec, false, 16.0, worldBounds);
    REQUIRE(res.is_success());
    CHECK(res.value().bounds().max.z() > 10.0);
  }

  SECTION("insetPatchWithVolume pushes intersecting control points down into recessed pocket")
  {
    const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};
    const auto volume =
      builder.createCuboid(vm::bbox3d{{16, 16, -32}, {48, 48, 32}}, "trigger")
      | kdl::value();

    const auto res = insetPatchWithVolume(patch, volume, false, 16.0, worldBounds);
    REQUIRE(res.is_success());
    const size_t midR = res.value().pointRowCount() / 2u;
    const size_t midC = res.value().pointColumnCount() / 2u;
    CHECK(res.value().controlPoint(midR, midC).z() < -10.0);
    // Corner outside volume stays at z=0
    CHECK(res.value().controlPoint(0u, 0u).z() == vm::approx{0.0});
  }

  SECTION("bevelPatchEdge places quadratic handle at tangent intersection for circular arc")
  {
    const auto res =
      bevelPatchEdge(patch, PatchEdgeSide::Right, 1, 16.0, false, 16.0, worldBounds);
    REQUIRE(res.is_success());
    const auto& bev = res.value();
    CHECK(bev.pointColumnCount() == 5u);
    const auto handle = bev.controlPoint(0u, 3u).xyz();
    CHECK(handle.x() == vm::approx{80.0});
    CHECK(handle.z() == vm::approx{0.0});
  }

  SECTION("twistPatch subdivides adaptively so 360-deg twist never collapses 3x3 patch")
  {
    const auto res = twistPatch(
      patch,
      0u,
      vm::vec3d{32, 32, 0},
      0.0,
      64.0,
      vm::Cd::two_pi(),
      true,
      false,
      16.0,
      worldBounds);
    REQUIRE(res.is_success());
    CHECK(res.value().pointColumnCount() >= 9u);
    const size_t midCol = res.value().pointColumnCount() / 2u;
    const auto p = res.value().controlPoint(0u, midCol).xyz();
    CHECK(std::hypot(p.y() - 32.0, p.z()) > 20.0);
  }

  SECTION("insetPatchWithVolume adapts resolution for small volumes and errors on misses")
  {
    const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};
    const auto smallVol =
      builder.createCuboid(vm::bbox3d{{26, 26, -16}, {38, 38, 16}}, "trigger")
      | kdl::value();
    const auto hitRes = insetPatchWithVolume(patch, smallVol, false, 16.0, worldBounds);
    REQUIRE(hitRes.is_success());
    CHECK(hitRes.value().bounds().min.z() < -10.0);

    const auto missVol =
      builder.createCuboid(vm::bbox3d{{200, 200, -16}, {232, 232, 16}}, "trigger")
      | kdl::value();
    CHECK(insetPatchWithVolume(patch, missVol, false, 16.0, worldBounds).is_error());
  }

  SECTION("createPatchFromPolygon emits outward CW winding for 5-gon and 6-gon")
  {
    for (const size_t sides : {size_t{5}, size_t{6}})
    {
      auto verts = std::vector<vm::vec3d>{};
      for (size_t i = 0u; i < sides; ++i)
      {
        const double ang = vm::Cd::two_pi() * double(i) / double(sides);
        verts.push_back(vm::vec3d{64.0 * std::cos(ang), 64.0 * std::sin(ang), 0.0});
      }
      const auto res = createPatchFromPolygon(verts, vm::vec3d{0, 0, 1}, 3u, 3u, "mat");
      REQUIRE(res.is_success());
      REQUIRE(res.value().size() >= 2u);
      for (const auto& p : res.value())
      {
        const auto node = PatchNode{p};
        for (const auto& pt : node.grid().points)
        {
          CHECK(pt.normal == vm::approx{vm::vec3d{0, 0, 1}, 1e-4});
        }
      }
    }
  }

  SECTION("tiny hollow cylinder and arch do not fail std::clamp")
  {
    const auto tinyBounds = vm::bbox3d{{0, 0, 0}, {2, 2, 16}};
    CHECK(
      createPatchCylinder(tinyBounds, vm::axis::z, 3u, 9u, true, 16.0, "mat").is_success());
    CHECK(createPatchArch(tinyBounds, vm::axis::z, 3u, 5u, 16.0, false, "mat").is_success());
  }

  SECTION("BezierPatch::invert flips grid normals cleanly")
  {
    auto inverted = patch;
    inverted.invert();
    const auto origNode = PatchNode{patch};
    const auto invNode = PatchNode{inverted};
    for (const auto& pt : origNode.grid().points)
    {
      CHECK(pt.normal == vm::approx{vm::vec3d{0, 0, 1}, 1e-4});
    }
    for (const auto& pt : invNode.grid().points)
    {
      CHECK(pt.normal == vm::approx{vm::vec3d{0, 0, -1}, 1e-4});
    }
  }

  SECTION("openPatchOuterEdges excludes collapsed cone apex")
  {
    const auto coneRes =
      createPatchCone(vm::bbox3d{{-64, -64, 0}, {64, 64, 128}}, vm::axis::z, 3u, 9u, "mat");
    REQUIRE(coneRes.is_success());
    const auto coneNode = PatchNode{coneRes.value().front()};
    const auto openSides = openPatchOuterEdges(coneNode);
    // Top row (r=0) is collapsed apex; Left/Right are closed seam; only Bottom rim is open
    REQUIRE(openSides.size() == 1u);
    CHECK(openSides.front().side == PatchEdgeSide::Bottom);
  }
}

} // namespace tb::mdl

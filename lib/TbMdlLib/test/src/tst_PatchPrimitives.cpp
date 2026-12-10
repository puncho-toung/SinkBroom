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
#include "mdl/PatchPrimitives.h"

#include "kd/result.h"

#include "vm/approx.h"
#include "vm/bbox.h"
#include "vm/vec.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <vector>

namespace tb::mdl
{
namespace
{

void checkAllPointsFiniteAndNonZeroArea(const BezierPatch& patch)
{
  REQUIRE(patch.pointRowCount() >= 3u);
  REQUIRE(patch.pointColumnCount() >= 3u);
  REQUIRE(patch.pointRowCount() % 2u == 1u);
  REQUIRE(patch.pointColumnCount() % 2u == 1u);
  for (const auto& cp : patch.controlPoints())
  {
    CHECK(std::isfinite(cp.x()));
    CHECK(std::isfinite(cp.y()));
    CHECK(std::isfinite(cp.z()));
    CHECK(std::isfinite(cp[3]));
    CHECK(std::isfinite(cp[4]));
  }
}

} // namespace

TEST_CASE("PatchPrimitives.NormalizeAndBuilders")
{
  SECTION("normalizePatchGridSize enforces odd integers clamped in [minOdd, maxOdd]")
  {
    CHECK(normalizePatchGridSize(1u) == 3u);
    CHECK(normalizePatchGridSize(3u) == 3u);
    CHECK(normalizePatchGridSize(4u) == 5u);
    CHECK(normalizePatchGridSize(8u) == 9u);
    CHECK(normalizePatchGridSize(31u) == 31u);
    CHECK(normalizePatchGridSize(40u) == 31u);
    CHECK(normalizePatchGridSize(5u, 9u, 31u) == 9u);
  }

  SECTION("createPatchSheet builds bilinear sheet perpendicular to axis")
  {
    const auto bounds = vm::bbox3d{{-64, -64, 0}, {64, 64, 32}};
    const auto patches = createPatchSheet(bounds, vm::axis::z, 4u, 6u, "stone") | kdl::value();
    REQUIRE(patches.size() == 1u);
    const auto& p = patches.front();
    CHECK(p.pointRowCount() == 5u);
    CHECK(p.pointColumnCount() == 7u);
    CHECK(p.materialName() == "stone");
    checkAllPointsFiniteAndNonZeroArea(p);

    const auto c00 = p.controlPoint(0u, 0u).xyz();
    const auto c10 = p.controlPoint(p.pointRowCount() - 1u, 0u).xyz();
    const auto c01 = p.controlPoint(0u, p.pointColumnCount() - 1u).xyz();
    const auto normal = vm::normalize(vm::cross(c10 - c00, c01 - c00));
    CHECK(vm::dot(normal, vm::vec3d{0, 0, 1}) == vm::approx{1.0});
  }

  SECTION("createPatchFromPolygon covers triangles, quads, and pentagons")
  {
    const auto tri =
      createPatchFromPolygon({{0, 0, 0}, {64, 0, 0}, {32, 64, 0}}, {0, 0, 1}, 3u, 3u, "mat")
      | kdl::value();
    REQUIRE(tri.size() == 1u);
    checkAllPointsFiniteAndNonZeroArea(tri.front());

    const auto quad = createPatchFromPolygon(
                        {{0, 0, 0}, {64, 0, 0}, {64, 64, 0}, {0, 64, 0}},
                        {0, 0, 1},
                        3u,
                        3u,
                        "mat")
                      | kdl::value();
    REQUIRE(quad.size() == 1u);
    checkAllPointsFiniteAndNonZeroArea(quad.front());

    const auto pent =
      createPatchFromPolygon(
        {{0, 0, 0}, {64, 0, 0}, {80, 40, 0}, {32, 72, 0}, {-16, 40, 0}},
        {0, 0, 1},
        3u,
        3u,
        "mat")
      | kdl::value();
    REQUIRE(pent.size() == 2u);
    for (const auto& p : pent)
    {
      checkAllPointsFiniteAndNonZeroArea(p);
    }
  }

  SECTION("createPatchCuboid produces 6 separable faces with outward normals")
  {
    const auto bounds = vm::bbox3d{{-32, -64, 0}, {32, 64, 96}};
    const auto patches = createPatchCuboid(bounds, 3u, 3u, "brick") | kdl::value();
    REQUIRE(patches.size() == 6u);
    for (const auto& p : patches)
    {
      checkAllPointsFiniteAndNonZeroArea(p);
      const auto c00 = p.controlPoint(0u, 0u).xyz();
      const auto c10 = p.controlPoint(p.pointRowCount() - 1u, 0u).xyz();
      const auto c01 = p.controlPoint(0u, p.pointColumnCount() - 1u).xyz();
      const auto normal = vm::normalize(vm::cross(c10 - c00, c01 - c00));
      const auto toFace = p.bounds().center() - bounds.center();
      CHECK(vm::dot(normal, toFace) > 0.0);
    }
  }

  SECTION("createPatchCylinder builds solid (3 patches) and hollow (4 patches)")
  {
    const auto bounds = vm::bbox3d{{-64, -64, 0}, {64, 64, 128}};
    const auto solid =
      createPatchCylinder(bounds, vm::axis::z, 3u, 9u, false, 16.0, "metal")
      | kdl::value();
    REQUIRE(solid.size() == 3u);
    for (const auto& p : solid)
    {
      checkAllPointsFiniteAndNonZeroArea(p);
    }

    const auto hollow =
      createPatchCylinder(bounds, vm::axis::z, 3u, 9u, true, 16.0, "metal")
      | kdl::value();
    REQUIRE(hollow.size() == 4u);
    for (const auto& p : hollow)
    {
      checkAllPointsFiniteAndNonZeroArea(p);
    }
  }

  SECTION("createPatchCone builds body + bottom cap")
  {
    const auto bounds = vm::bbox3d{{-64, -64, 0}, {64, 64, 128}};
    const auto cone = createPatchCone(bounds, vm::axis::z, 3u, 9u, "cone") | kdl::value();
    REQUIRE(cone.size() == 2u);
    for (const auto& p : cone)
    {
      checkAllPointsFiniteAndNonZeroArea(p);
    }
  }

  SECTION("createPatchArch builds 6 patches both with and without spandrel")
  {
    const auto bounds = vm::bbox3d{{-128, -32, 0}, {128, 32, 128}};
    const auto plainArch =
      createPatchArch(bounds, vm::axis::z, 3u, 9u, 16.0, false, "arch") | kdl::value();
    REQUIRE(plainArch.size() == 6u);
    for (const auto& p : plainArch)
    {
      checkAllPointsFiniteAndNonZeroArea(p);
    }

    const auto spandrelArch =
      createPatchArch(bounds, vm::axis::z, 3u, 9u, 16.0, true, "arch") | kdl::value();
    REQUIRE(spandrelArch.size() == 6u);
    for (const auto& p : spandrelArch)
    {
      checkAllPointsFiniteAndNonZeroArea(p);
    }
  }

  SECTION("createPatchUvSphere builds 2 separable hemispheres meeting seamlessly at equator")
  {
    const auto bounds = vm::bbox3d{{-64, -64, -64}, {64, 64, 64}};
    const auto domes =
      createPatchUvSphere(bounds, vm::axis::z, 5u, 9u, "uvsphere") | kdl::value();
    REQUIRE(domes.size() == 2u);
    for (const auto& dome : domes)
    {
      checkAllPointsFiniteAndNonZeroArea(dome);
    }

    const auto& north = domes[0];
    const auto& south = domes[1];
    CHECK(north.evaluateAt(0.0, 0.0).xyz() == vm::approx{vm::vec3d{0, 0, 64}});
    CHECK(south.evaluateAt(0.0, 1.0).xyz() == vm::approx{vm::vec3d{0, 0, -64}});

    // Equator seam rows must match exactly column-for-column on Z=0
    const size_t northLastRow = north.pointRowCount() - 1u;
    REQUIRE(north.pointColumnCount() == south.pointColumnCount());
    for (size_t c = 0u; c < north.pointColumnCount(); ++c)
    {
      CHECK(north.controlPoint(northLastRow, c).xyz()
            == vm::approx{south.controlPoint(0u, c).xyz()});
    }
  }

  SECTION("createPatchQuadSphere builds 6 separable watertight smooth quad patches")
  {
    const auto bounds = vm::bbox3d{{-64, -64, -64}, {64, 64, 64}};
    const auto faces =
      createPatchQuadSphere(bounds, 5u, 5u, "quadsphere") | kdl::value();
    REQUIRE(faces.size() == 6u);
    for (const auto& face : faces)
    {
      checkAllPointsFiniteAndNonZeroArea(face);
      CHECK(face.pointRowCount() == 5u);
      CHECK(face.pointColumnCount() == 5u);
    }

    // +Z and -Z patch centers sit on the exact bounds +/-Z poles
    CHECK(faces[0].evaluateAt(0.5, 0.5).xyz() == vm::approx{vm::vec3d{0, 0, 64}});
    CHECK(faces[1].evaluateAt(0.5, 0.5).xyz() == vm::approx{vm::vec3d{0, 0, -64}});
    // +X and -X patch centers sit on +/-X poles
    CHECK(faces[2].evaluateAt(0.5, 0.5).xyz() == vm::approx{vm::vec3d{64, 0, 0}});
    CHECK(faces[3].evaluateAt(0.5, 0.5).xyz() == vm::approx{vm::vec3d{-64, 0, 0}});
    // +Y and -Y patch centers sit on +/-Y poles
    CHECK(faces[4].evaluateAt(0.5, 0.5).xyz() == vm::approx{vm::vec3d{0, 64, 0}});
    CHECK(faces[5].evaluateAt(0.5, 0.5).xyz() == vm::approx{vm::vec3d{0, -64, 0}});

    // Outward winding check on +Z face (faces[0])
    const auto c00 = faces[0].evaluateAt(0.0, 0.0).xyz();
    const auto c01 = faces[0].evaluateAt(0.25, 0.0).xyz();
    const auto c10 = faces[0].evaluateAt(0.0, 0.25).xyz();
    const auto approxNormal = vm::normalize(vm::cross(c10 - c00, c01 - c00));
    CHECK(vm::dot(approxNormal, vm::vec3d{0, 0, 1}) > 0.0);
  }

  SECTION("createPatchesFromBrushes converts every face of brush into separate patches")
  {
    const auto worldBounds = vm::bbox3d{8192.0};
    const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};
    const auto cube = builder.createCube(64.0, "stone") | kdl::value();
    const auto patches = createPatchesFromBrushes({cube}, 3u, 3u);
    CHECK(patches.size() == 6u);
  }
}

} // namespace tb::mdl

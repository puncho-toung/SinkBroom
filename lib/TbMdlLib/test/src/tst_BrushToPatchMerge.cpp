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
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/BrushToPatchMerge.h"
#include "mdl/CatchConfig.h"
#include "mdl/CircleShape.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Patches.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/Selection.h"
#include "mdl/WorldNode.h"

#include "kd/result.h"

#include "vm/approx.h"
#include "vm/bbox.h"
#include "vm/vec.h"
#include "vm/vec_io.h" // IWYU pragma: keep

#include <cmath>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace
{

/*
 * Calls f(c0, c1, c2, c3, center) for every 3x3 sub-surface of the given patch, where
 * c0 .. c3 are its corners at (0, 0), (0, 2), (2, 2) and (2, 0) and center is its center
 * control point.
 */
template <typename F>
void forEachSubSurface(const BezierPatch& patch, const F& f)
{
  for (size_t row = 0; row + 2 < patch.pointRowCount(); row += 2)
  {
    for (size_t col = 0; col + 2 < patch.pointColumnCount(); col += 2)
    {
      f(patch.controlPoint(row, col).xyz(),
        patch.controlPoint(row, col + 2).xyz(),
        patch.controlPoint(row + 2, col + 2).xyz(),
        patch.controlPoint(row + 2, col).xyz(),
        patch.controlPoint(row + 1, col + 1).xyz());
    }
  }
}

// The area of the patches, assuming that every sub-surface is a flat bilinear quad (or a
// triangle with two corners collapsed), as the merged brush surfaces are.
double totalArea(const std::vector<BezierPatch>& patches)
{
  auto result = 0.0;
  for (const auto& patch : patches)
  {
    forEachSubSurface(
      patch,
      [&](const auto& c0, const auto& c1, const auto& c2, const auto& c3, const auto&) {
        result += 0.5 * vm::length(vm::cross(c2 - c0, c3 - c1));
      });
  }
  return result;
}

size_t subSurfaceCount(const std::vector<BezierPatch>& patches)
{
  auto result = size_t{0};
  for (const auto& patch : patches)
  {
    result += patch.surfaceRowCount() * patch.surfaceColumnCount();
  }
  return result;
}

// Whether every sub-surface's normal, cross(c3 - c0, c1 - c0), points away from the given
// point, i.e. whether the patches of a convex-ish solid are wound outward.
bool allSubSurfacesFaceAwayFrom(
  const std::vector<BezierPatch>& patches, const vm::vec3d& point)
{
  auto result = true;
  for (const auto& patch : patches)
  {
    forEachSubSurface(
      patch,
      [&](
        const auto& c0, const auto& c1, const auto&, const auto& c3, const auto& center) {
        const auto normal = vm::cross(c3 - c0, c1 - c0);
        if (vm::dot(normal, center - point) <= 0.0)
        {
          result = false;
        }
      });
  }
  return result;
}

bool strictlyInside(const vm::vec3d& point, const vm::bbox3d& bounds)
{
  constexpr auto margin = 0.5;
  for (size_t i = 0; i < 3; ++i)
  {
    if (point[i] <= bounds.min[i] + margin || point[i] >= bounds.max[i] - margin)
    {
      return false;
    }
  }
  return true;
}

size_t countPatchNodes(const Map& map)
{
  auto result = size_t{0};
  for (const auto* child : map.worldNode().defaultLayer()->children())
  {
    if (dynamic_cast<const PatchNode*>(child))
    {
      ++result;
    }
  }
  return result;
}

std::vector<BezierPatch> selectedPatches(const Map& map)
{
  auto result = std::vector<BezierPatch>{};
  for (const auto* patchNode : map.selection().patches)
  {
    result.push_back(patchNode->patch());
  }
  return result;
}

} // namespace

TEST_CASE("BrushToPatchMerge")
{
  const auto worldBounds = vm::bbox3d{8192.0};
  const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};

  SECTION("no brushes")
  {
    CHECK(convertAndMergeBrushesToPatches(std::vector<const Brush*>{}).empty());
  }

  SECTION("single cube")
  {
    const auto cube =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value();

    const auto patches = convertAndMergeBrushesToPatches({&cube});

    // Under default 61-deg crease angle, 90-deg box faces stay cleanly separated
    CHECK(patches.size() == 6u);
    CHECK(subSurfaceCount(patches) == 6u);
    CHECK(totalArea(patches) == Catch::Approx(6.0 * 64.0 * 64.0));
    CHECK(allSubSurfacesFaceAwayFrom(patches, vm::vec3d{32, 32, 32}));
    for (const auto& patch : patches)
    {
      CHECK(patch.materialName() == "material");
      CHECK(patch.pointRowCount() % 2u == 1u);
      CHECK(patch.pointColumnCount() % 2u == 1u);
    }
  }

  SECTION("two touching cubes")
  {
    const auto cube1 =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value();
    const auto cube2 =
      builder.createCuboid(vm::bbox3d{{64, 0, 0}, {128, 64, 64}}, "material")
      | kdl::value();

    const auto patches = convertAndMergeBrushesToPatches({&cube1, &cube2});

    // the two internal faces at x = 64 are gone, and the four pairs of coplanar outer
    // faces are merged, leaving one tile per side of the combined 128x64x64 box
    CHECK(subSurfaceCount(patches) == 6u);
    CHECK(
      totalArea(patches)
      == Catch::Approx(2.0 * (128.0 * 64.0 + 128.0 * 64.0 + 64.0 * 64.0)));
    CHECK(allSubSurfacesFaceAwayFrom(patches, vm::vec3d{64, 32, 32}));

    // no sub-surface corner lies on the removed seam at x = 64 (the edge midpoints of the
    // merged 128 unit long tiles do, which is expected)
    for (const auto& patch : patches)
    {
      for (size_t row = 0; row < patch.pointRowCount(); row += 2)
      {
        for (size_t col = 0; col < patch.pointColumnCount(); col += 2)
        {
          CAPTURE(row, col);
          CHECK(std::abs(patch.controlPoint(row, col).x() - 64.0) > 1e-6);
        }
      }
    }

    SECTION("the order of the brushes does not matter")
    {
      const auto reversed = convertAndMergeBrushesToPatches({&cube2, &cube1});
      CHECK(subSurfaceCount(reversed) == 6u);
      CHECK(totalArea(reversed) == Catch::Approx(totalArea(patches)));
    }
  }

  SECTION("two identical cubes keep only one copy of the duplicate faces")
  {
    const auto cube1 =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value();
    const auto cube2 = cube1;

    const auto patches = convertAndMergeBrushesToPatches({&cube1, &cube2});

    CHECK(subSurfaceCount(patches) == 6u);
    CHECK(totalArea(patches) == Catch::Approx(6.0 * 64.0 * 64.0));
  }

  SECTION("two overlapping cubes")
  {
    const auto bounds1 = vm::bbox3d{{0, 0, 0}, {64, 64, 64}};
    const auto bounds2 = vm::bbox3d{{32, 32, 32}, {96, 96, 96}};
    const auto cube1 = builder.createCuboid(bounds1, "material") | kdl::value();
    const auto cube2 = builder.createCuboid(bounds2, "material") | kdl::value();

    const auto patches = convertAndMergeBrushesToPatches({&cube1, &cube2});

    // each cube loses three 32x32 squares of its surface that are buried in the other
    const auto expectedArea = 2.0 * 6.0 * 64.0 * 64.0 - 6.0 * 32.0 * 32.0;
    CHECK(totalArea(patches) == Catch::Approx(expectedArea));

    // only the outer shell survives: no part of the surface lies inside either cube
    for (const auto& patch : patches)
    {
      forEachSubSurface(
        patch,
        [&](
          const auto& c0,
          const auto& c1,
          const auto& c2,
          const auto& c3,
          const auto& center) {
          for (const auto& point : {c0, c1, c2, c3, center})
          {
            CAPTURE(point);
            CHECK_FALSE(strictlyInside(point, bounds1));
            CHECK_FALSE(strictlyInside(point, bounds2));
          }
        });
    }
  }

  SECTION("cubes with different materials are not merged")
  {
    const auto cube1 =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material1")
      | kdl::value();
    const auto cube2 =
      builder.createCuboid(vm::bbox3d{{64, 0, 0}, {128, 64, 64}}, "material2")
      | kdl::value();

    const auto patches = convertAndMergeBrushesToPatches({&cube1, &cube2});

    // the internal faces are still removed, but the coplanar faces stay separate
    CHECK(subSurfaceCount(patches) == 10u);
    CHECK(
      totalArea(patches)
      == Catch::Approx(2.0 * (128.0 * 64.0 + 128.0 * 64.0 + 64.0 * 64.0)));
  }

  SECTION("24-sided cone")
  {
    const auto cone = builder.createCone(
                        vm::bbox3d{{-64, -64, 0}, {64, 64, 128}},
                        EdgeAlignedCircle{24},
                        vm::axis::z,
                        "material")
                      | kdl::value();
    REQUIRE(cone.faceCount() == 25u);

    auto baseArea = 0.0;
    auto sideArea = 0.0;
    auto apex = vm::vec3d{};
    for (const auto& face : cone.faces())
    {
      if (face.normal().z() < -0.99)
      {
        baseArea += face.area();
      }
      else
      {
        sideArea += face.area();
        for (const auto& vertex : face.vertexPositions())
        {
          if (vertex.z() > 127.0)
          {
            apex = vertex;
          }
        }
      }
    }
    REQUIRE(apex.z() > 127.0);

    const auto patches = convertAndMergeBrushesToPatches({&cone});

    auto sidePatches = std::vector<BezierPatch>{};
    auto capPatches = std::vector<BezierPatch>{};
    for (const auto& patch : patches)
    {
      if (patch.pointRowCount() == 3u && patch.pointColumnCount() == 49u)
      {
        sidePatches.push_back(patch);
      }
      else
      {
        capPatches.push_back(patch);
      }
    }

    // all 24 side triangles are welded into one 3x49 patch
    REQUIRE(sidePatches.size() == 1u);
    const auto& sidePatch = sidePatches.front();

    // the bottom row of the side patch is collapsed onto the apex, the top row runs
    // around the base
    for (size_t col = 0; col < sidePatch.pointColumnCount(); ++col)
    {
      CAPTURE(col);
      CHECK(vm::approx{sidePatch.controlPoint(2, col).xyz(), 1e-6} == apex);
      CHECK(sidePatch.controlPoint(0, col).z() == Catch::Approx(0.0).margin(1e-6));
    }

    CHECK(totalArea(sidePatches) == Catch::Approx(sideArea));

    // the base cap is covered by the remaining patch(es), all flat at z = 0
    CHECK_FALSE(capPatches.empty());
    for (const auto& patch : capPatches)
    {
      for (const auto& point : patch.controlPoints())
      {
        CHECK(point.z() == Catch::Approx(0.0).margin(1e-6));
      }
    }
    CHECK(totalArea(capPatches) == Catch::Approx(baseArea));

    CHECK(allSubSurfacesFaceAwayFrom(patches, vm::vec3d{0, 0, 32}));
  }

  SECTION("24-sided cylinder")
  {
    const auto cylinder = builder.createCylinder(
                            vm::bbox3d{{-32, -32, 0}, {32, 32, 256}},
                            EdgeAlignedCircle{24},
                            vm::axis::z,
                            "material")
                          | kdl::value();
    REQUIRE(cylinder.faceCount() == 26u);

    auto sideArea = 0.0;
    auto capArea = 0.0;
    for (const auto& face : cylinder.faces())
    {
      if (std::abs(face.normal().z()) > 0.99)
      {
        capArea += face.area();
      }
      else
      {
        sideArea += face.area();
      }
    }

    const auto patches = convertAndMergeBrushesToPatches({&cylinder});

    auto sidePatches = std::vector<BezierPatch>{};
    auto capPatches = std::vector<BezierPatch>{};
    for (const auto& patch : patches)
    {
      if (patch.pointRowCount() == 3u && patch.pointColumnCount() == 49u)
      {
        sidePatches.push_back(patch);
      }
      else
      {
        capPatches.push_back(patch);
      }
    }

    // all 24 side quads are welded into one 3x49 patch
    REQUIRE(sidePatches.size() == 1u);
    CHECK(totalArea(sidePatches) == Catch::Approx(sideArea));
    CHECK(totalArea(capPatches) == Catch::Approx(capArea));

    // the side patch's rows run around the cylinder at constant height
    const auto& sidePatch = sidePatches.front();
    for (const size_t row : {size_t{0}, size_t{2}})
    {
      const auto z = sidePatch.controlPoint(row, 0).z();
      CHECK((z == Catch::Approx(0.0).margin(1e-6) || z == Catch::Approx(256.0)));
      for (size_t col = 0; col < sidePatch.pointColumnCount(); ++col)
      {
        CAPTURE(row, col);
        CHECK(sidePatch.controlPoint(row, col).z() == Catch::Approx(z).margin(1e-6));
      }
    }

    CHECK(allSubSurfacesFaceAwayFrom(patches, vm::vec3d{0, 0, 128}));
  }

  SECTION("all generated PatchNode normals are finite unit vectors with zero corner NaNs")
  {
    const auto bounds1 = vm::bbox3d{{0, 0, 0}, {64, 64, 64}};
    const auto bounds2 = vm::bbox3d{{32, 32, 32}, {96, 96, 96}};
    const auto cube1 = builder.createCuboid(bounds1, "material") | kdl::value();
    const auto cube2 = builder.createCuboid(bounds2, "material") | kdl::value();
    const auto cone = builder.createCone(
                        vm::bbox3d{{-64, -64, 0}, {64, 64, 128}},
                        EdgeAlignedCircle{24},
                        vm::axis::z,
                        "material")
                      | kdl::value();

    const auto checkPatchSet = [](const std::vector<BezierPatch>& patches) {
      REQUIRE_FALSE(patches.empty());
      for (const auto& patch : patches)
      {
        const auto node = PatchNode{patch};
        for (const auto& pt : node.grid().points)
        {
          CHECK(std::isfinite(pt.normal.x()));
          CHECK(std::isfinite(pt.normal.y()));
          CHECK(std::isfinite(pt.normal.z()));
          CHECK(vm::length(pt.normal) == Catch::Approx(1.0).margin(1e-4));
        }
      }
    };

    const auto overlapPatches = convertAndMergeBrushesToPatches({&cube1, &cube2});
    checkPatchSet(overlapPatches);
    // Overlapping cubes decompose cleanly into rectilinear quads with zero collapsed corners
    for (const auto& patch : overlapPatches)
    {
      forEachSubSurface(
        patch,
        [](const auto& c0, const auto& c1, const auto& c2, const auto& c3, const auto&) {
          CHECK(vm::distance(c0, c1) > 1e-2);
          CHECK(vm::distance(c1, c2) > 1e-2);
          CHECK(vm::distance(c2, c3) > 1e-2);
          CHECK(vm::distance(c3, c0) > 1e-2);
        });
    }

    checkPatchSet(convertAndMergeBrushesToPatches({&cone}));
  }

  SECTION("coplanar faces with distinct UV alignment are not merged together")
  {
    const auto valveBuilder = BrushBuilder{MapFormat::Valve, worldBounds};
    const auto cube1 =
      valveBuilder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value();
    auto cube2 =
      valveBuilder.createCuboid(vm::bbox3d{{64, 0, 0}, {128, 64, 64}}, "material")
      | kdl::value();
    for (auto& face : cube2.faces())
    {
      REQUIRE(face.rotateUv(45.0f).is_success());
    }

    const auto patches = convertAndMergeBrushesToPatches({&cube1, &cube2});
    // Internal face at x=64 is removed, but the 10 outer faces stay distinct due to UV mismatch
    CHECK(subSurfaceCount(patches) == 10u);
  }
}

TEST_CASE("Map_Patches.convertAndMergeBrushesToPatches")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();

  SECTION("Does nothing if no brushes are selected")
  {
    CHECK_FALSE(convertAndMergeBrushesToPatches(map));
    CHECK(countPatchNodes(map) == 0u);
  }

  SECTION("Replaces the selected brushes with merged patches")
  {
    const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode1 = new BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value()};
    auto* brushNode2 = new BrushNode{
      builder.createCuboid(vm::bbox3d{{64, 0, 0}, {128, 64, 64}}, "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode1, brushNode2}}});
    selectNodes(map, {brushNode1, brushNode2});

    const auto expectedArea = 2.0 * (128.0 * 64.0 + 128.0 * 64.0 + 64.0 * 64.0);

    REQUIRE(convertAndMergeBrushesToPatches(map));

    CHECK(brushNode1->parent() == nullptr);
    CHECK(brushNode2->parent() == nullptr);
    CHECK(map.selection().hasOnlyPatches());

    const auto patches = selectedPatches(map);
    const auto patchCount = patches.size();
    CHECK(patchCount > 0u);
    CHECK(countPatchNodes(map) == patchCount);
    CHECK(subSurfaceCount(patches) == 6u);
    CHECK(totalArea(patches) == Catch::Approx(expectedArea));

    SECTION("Undo and redo")
    {
      map.undoCommand();

      CHECK(brushNode1->parent() != nullptr);
      CHECK(brushNode2->parent() != nullptr);
      CHECK(countPatchNodes(map) == 0u);

      map.redoCommand();

      CHECK(brushNode1->parent() == nullptr);
      CHECK(brushNode2->parent() == nullptr);
      CHECK(countPatchNodes(map) == patchCount);
    }
  }
}

} // namespace tb::mdl

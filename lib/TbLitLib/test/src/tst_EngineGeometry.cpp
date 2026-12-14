/*
 Copyright (C) 2026 TrenchBroom contributors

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

#include "LitMapFixture.h"
#include "LitTestUtils.h"
#include "lit/EngineGeometry.h"
#include "lit/MaterialDecls.h"
#include "lit/Snapshot.h"

#include <algorithm>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <future>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::lit
{
namespace
{

EngineDrawVert vertAt(
  const float x, const float y, const float z, const float s, const float t)
{
  auto v = engineClearedVert();
  v.xyz = {x, y, z};
  engineSetTexCoord(v, s, t);
  engineSetNormal(v, {0, 0, 1});
  return v;
}

} // namespace

TEST_CASE("EngineGeometry: the idDrawVert encoders")
{
  // F32toF16 truncates: 1/3 has no exact half, the next half up is not taken
  const auto third = engineF16toF32(engineF32toF16(1.0f / 3.0f));
  CHECK(third < 1.0f / 3.0f);
  CHECK(engineF16toF32(engineF32toF16(0.5f)) == 0.5f);
  // below 2^-14 flushes to zero, beyond the range clamps to 0x7BFF
  CHECK(engineF32toF16(0.00001f) == 0);
  CHECK(engineF32toF16(1.0e6f) == 0x7BFF);

  auto v = engineClearedVert();
  CHECK(v.color == std::array<std::uint8_t, 4>{255, 255, 255, 255});
  CHECK(v.color2 == std::array<std::uint8_t, 4>{0, 0, 0, 0});
  engineSetNormal(v, {0, 0, 1});
  CHECK(v.normal[0] == 128);
  CHECK(v.normal[2] == 255);
  const auto n = engineNormal(v);
  CHECK(std::abs(n[2] - 1.0f) < 0.001f);
}

TEST_CASE("EngineGeometry: WriteFloat's text is the C locale's (V.6)")
{
  // the reference: the C runtime's "%1.10f" in the "C" locale (dmap/output.cpp WriteFloat
  // through FS_WriteFloatString), for non-integers, and one value whose tenth decimal is
  // an exact tie
  const auto reference = [](const float value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%1.10f", double(value));
    auto text = std::string{buffer};
    while (!text.empty() && text.back() == '0')
    {
      text.pop_back();
    }
    while (!text.empty() && text.back() == '.')
    {
      text.pop_back();
    }
    return text;
  };
  REQUIRE(std::string{std::setlocale(LC_NUMERIC, nullptr)} == "C");
  auto random = std::mt19937{5};
  auto mismatches = 0;
  for (auto i = 0; i < 20000; ++i)
  {
    const auto exponent = int(random() % 30) - 16;
    const auto value =
      float(std::ldexp(double(random() % 100000) / 100000.0 + 0.001, exponent))
      * (random() % 2 ? -1.0f : 1.0f);
    if (std::fabs(value - std::rint(value)) < 0.001f)
    {
      continue;
    }
    mismatches += engineProcFloatText(value) == reference(value) ? 0 : 1;
  }
  CHECK(mismatches == 0);
  CHECK(engineProcFloatText(4768.37158203125f) == reference(4768.37158203125f));
  CHECK(engineProcFloatText(-0.0012345678f) == reference(-0.0012345678f));

  // a locale whose decimal point is a comma changes nothing
  auto switched = false;
  for (const auto* name : {"de-DE", "de_DE.UTF-8", "de_DE", "German_Germany.1252"})
  {
    if (std::setlocale(LC_NUMERIC, name))
    {
      switched = true;
      break;
    }
  }
  if (switched)
  {
    CHECK(engineProcFloatText(0.5f) == "0.5");
    CHECK(engineProcFloatText(-16.125f) == "-16.125");
    std::setlocale(LC_NUMERIC, "C");
  }
  else
  {
    WARN("no comma locale on this machine; the locale half was not run");
  }
}

TEST_CASE("EngineGeometry: Valve texture coordinates and WriteFloat")
{
  // GetTextureVectors multiplies by 1 / scale; TriListForSide divides by the image size
  const auto texture = EngineValveTexture{{1, 0, 0}, 16, {0, -1, 0}, 8, 0.5f, 0.5f};
  const auto st = engineValveTexCoord({8, -128, 0}, texture, 64, 32);
  CHECK(st[0] == (8.0f * (1.0f / 0.5f) + 16.0f) / 64.0f);
  CHECK(st[1] == (128.0f * (1.0f / 0.5f) + 8.0f) / 32.0f);

  CHECK(engineProcFloatText(8.0f) == "8");
  CHECK(engineProcFloatText(-16.0004f) == "-16");
  CHECK(engineProcFloatText(0.5f) == "0.5");
  CHECK(engineProcFloatText(8.25f) == "8.25");
  CHECK(engineProcFloatText(1.0f / 255.0f) == "0.0039215689");
}

TEST_CASE("EngineGeometry: idWinding::Split")
{
  // a floor quad from x = -16 to 16, wound clockwise seen from above (the engine's order)
  const auto quad =
    std::vector<EngineVec3>{{-16, -16, 0}, {-16, 16, 0}, {16, 16, 0}, {16, -16, 0}};
  const auto plane = engineWindingPlane(quad);
  REQUIRE(plane);
  CHECK(plane->c == 1.0f);

  SECTION("a crossing plane cuts it in two")
  {
    const auto split = engineSplitWinding(quad, EnginePlane{1, 0, 0, 0}, 0.1f);
    REQUIRE(split);
    CHECK(split->side == EngineSplitSide::Cross);
    CHECK(split->front.size() == 4u);
    CHECK(split->back.size() == 4u);
  }

  SECTION("on the plane, it goes to the side its own normal agrees with")
  {
    const auto same = engineSplitWinding(quad, *plane, 0.1f);
    REQUIRE(same);
    CHECK(same->side == EngineSplitSide::Front);
    CHECK(same->front.size() == 4u);
    CHECK(same->back.empty());

    const auto flipped = engineSplitWinding(quad, engineFlippedPlane(*plane), 0.1f);
    REQUIRE(flipped);
    CHECK(flipped->side == EngineSplitSide::Back);
    CHECK(flipped->front.empty());
    CHECK(flipped->back.size() == 4u);
  }

  SECTION("the bound refuses an oversized winding")
  {
    auto many = std::vector<EngineVec3>(
      std::size_t(engineBounds::MaxWindingPoints + 1), EngineVec3{0, 0, 0});
    CHECK_FALSE(engineSplitWinding(many, EnginePlane{1, 0, 0, 0}, 0.1f));
  }
}

TEST_CASE("EngineGeometry: dmap's side plane and plane identity")
{
  // TB's three points of a +z face at z = 0
  const auto plane = engineSidePlane({272, 144, 0}, {272, 145, 0}, {273, 144, 0});
  REQUIRE(plane);
  CHECK(plane->c == 1.0f);
  CHECK(plane->d == 0.0f);
  CHECK(enginePlanesEqual(*plane, EnginePlane{0, 0, 1, 0.005f}, 0.00001f, 0.01f));
  CHECK_FALSE(enginePlanesEqual(*plane, EnginePlane{0, 0, 1, 0.02f}, 0.00001f, 0.01f));
  CHECK(enginePlanesEqual(
    engineFlippedPlane(*plane), EnginePlane{0, 0, -1, 0}, 0.00001f, 0.01f));
  CHECK_FALSE(engineSidePlane({0, 0, 0}, {1, 0, 0}, {2, 0, 0}));
}

TEST_CASE("EngineGeometry: patches")
{
  auto patch = EnginePatch{};
  patch.width = 3;
  patch.height = 3;
  for (auto i = 0; i < 3; ++i)
  {
    for (auto j = 0; j < 3; ++j)
    {
      // [i·width + j]: i the column, j the row
      patch.controlPoints.push_back(vertAt(
        float(j) * 32,
        j == 1 ? 16.0f : 0.0f,
        float(i) * 32,
        float(j) * 0.5f,
        float(i) * 0.5f));
    }
  }

  SECTION("patchDef2 subdivides by error, triangles rotated")
  {
    const auto surface = engineSubdividePatch(patch);
    REQUIRE(surface);
    CHECK(surface->verts.size() > 9u);
    CHECK(surface->indexes.size() % 3 == 0u);
    // R1.3: the bound from the control points holds what Subdivide made
    const auto [width, height] = patchSubdivisionBound(patch, 1000000);
    CHECK(std::size_t(width * height) >= surface->verts.size());
  }

  SECTION("patchDef3 subdivides explicitly")
  {
    patch.explicitSubdivisions = true;
    patch.horizontalSubdivisions = 3;
    patch.verticalSubdivisions = 3;
    const auto surface = engineSubdividePatch(patch);
    REQUIRE(surface);
    CHECK(surface->verts.size() == 16u);
    CHECK(surface->indexes.size() == 54u);
  }

  SECTION("K19: patches beyond the bounds are refused")
  {
    auto error = std::string{};
    patch.explicitSubdivisions = true;
    patch.horizontalSubdivisions = 65;
    patch.verticalSubdivisions = 1;
    CHECK_FALSE(engineSubdividePatch(patch, &error));
    CHECK_FALSE(error.empty());

    auto huge = EnginePatch{};
    huge.width = 101;
    huge.height = 3;
    huge.controlPoints.resize(303);
    CHECK_FALSE(engineSubdividePatch(huge, &error));
  }

  SECTION("V.3: a patch whose subdivision would never end is refused before it runs")
  {
    // at z = 1e8 the float spacing is 8: a 16-unit bump stays as curved after every
    // halving, and the engine's Subdivide would insert columns for ever
    auto endless = EnginePatch{};
    endless.width = 3;
    endless.height = 3;
    for (auto i = 0; i < 3; ++i)
    {
      for (auto j = 0; j < 3; ++j)
      {
        endless.controlPoints.push_back(
          vertAt(float(j) * 16, float(i) * 16, 1.0e8f + (j == 1 ? 16.0f : 0.0f), 0, 0));
      }
    }
    const auto [width, height] = patchSubdivisionBound(endless, 1000000);
    CHECK(width * height > 1000000);
    auto error = std::string{};
    CHECK_FALSE(engineSubdividePatch(endless, &error));
    CHECK(error.find("never end") != std::string::npos);
    static_cast<void>(drainEngineMessagesForThread(std::this_thread::get_id()));
  }

  SECTION("R1.3: a subdivision that would overflow the stack is refused before it runs")
  {
    // rows and columns that swing by 512 units: each span's midpoint deviates by 256,
    // three halvings, 785 × 785 vertices and 17 MB of GenerateEdgeIndexes' _alloca16
    const auto swinging = [](const int side) {
      auto swing = EnginePatch{};
      swing.width = side;
      swing.height = side;
      for (auto i = 0; i < side; ++i)
      {
        for (auto j = 0; j < side; ++j)
        {
          swing.controlPoints.push_back(vertAt(
            float(j) * 64,
            float(j % 2 + i % 2) * 512.0f,
            float(i) * 64,
            float(j) * 0.5f,
            float(i) * 0.5f));
        }
      }
      return swing;
    };
    const auto big = swinging(99);
    CHECK(patchSubdivisionBound(big, 1000000) == std::array<std::int64_t, 2>{785, 785});
    auto error = std::string{};
    CHECK_FALSE(engineSubdividePatch(big, &error));
    CHECK(error.find("stack") != std::string::npos);

    // the same swings on 9 × 9 control points are subdivided, within the bound
    const auto small = swinging(9);
    const auto [width, height] = patchSubdivisionBound(small, 1000000);
    CHECK(width == 65);
    CHECK(height == 65);
    const auto surface = engineSubdividePatch(small, &error);
    REQUIRE(surface);
    CHECK(std::size_t(width * height) >= surface->verts.size());
    static_cast<void>(drainEngineMessagesForThread(std::this_thread::get_id()));
  }
}

namespace
{

// a 3 × 3 patch, [i·width + j] with i the column and j the row (along the engine's
// width), its points from position(j, i)
template <typename Position>
EnginePatch patch3x3(const Position& position)
{
  auto patch = EnginePatch{};
  patch.width = 3;
  patch.height = 3;
  for (auto i = 0; i < 3; ++i)
  {
    for (auto j = 0; j < 3; ++j)
    {
      const auto p = position(j, i);
      patch.controlPoints.push_back(
        vertAt(p[0], p[1], p[2], float(j) * 0.5f, float(i) * 0.5f));
    }
  }
  return patch;
}

bool polygonsConsistent(const EngineCollisionPolygons& polygons)
{
  auto count = std::size_t{0};
  for (const auto size : polygons.polygonSizes)
  {
    if (size != 3 && size != 4)
    {
      return false;
    }
    count += size;
  }
  return count == polygons.points.size();
}

} // namespace

TEST_CASE("EngineGeometry: patch collision polygons (CollisionModel_load.cpp)")
{
  SECTION("explicit subdivisions give the explicit grid")
  {
    // curved along both axes: no row or column is linear, so removeLinear keeps them all
    auto patch = patch3x3([](const int j, const int i) {
      return EngineVec3{
        float(j) * 32, (j == 1 ? 16.0f : 0.0f) + (i == 1 ? 16.0f : 0.0f), float(i) * 32};
    });
    patch.explicitSubdivisions = true;
    patch.horizontalSubdivisions = 3;
    patch.verticalSubdivisions = 2;

    const auto polygons = enginePatchCollisionPolygons(patch);
    REQUIRE(polygons);
    CHECK(polygons->width == 4);
    CHECK(polygons->height == 3);
    CHECK(polygonsConsistent(*polygons));
    // a translation surface: every cell is a parallelogram, one quad a cell
    CHECK(
      polygons->polygonSizes
      == std::vector<std::uint8_t>{4, 4, 4, 4, 4, 4});

    // the corners are the explicit subdivision's own points (the draw subdivision of the
    // same counts), cell (0, 0) first: v1, v2 = v1 + 1, v3 = v1 + width + 1, v4 = v1 + width
    const auto surface = engineSubdividePatch(patch);
    REQUIRE(surface);
    REQUIRE(surface->verts.size() == 12u);
    CHECK(polygons->points[0] == surface->verts[0].xyz);
    CHECK(polygons->points[1] == surface->verts[1].xyz);
    CHECK(polygons->points[2] == surface->verts[5].xyz);
    CHECK(polygons->points[3] == surface->verts[4].xyz);
  }

  SECTION("explicit subdivisions of a linear axis are removed (removeLinear)")
  {
    // curved along the width only: the height's inner row is linear
    auto patch = patch3x3([](const int j, const int i) {
      return EngineVec3{float(j) * 32, j == 1 ? 16.0f : 0.0f, float(i) * 32};
    });
    patch.explicitSubdivisions = true;
    patch.horizontalSubdivisions = 3;
    patch.verticalSubdivisions = 2;

    const auto polygons = enginePatchCollisionPolygons(patch);
    REQUIRE(polygons);
    CHECK(polygons->width == 4);
    CHECK(polygons->height == 2);
    CHECK(polygons->polygonSizes == std::vector<std::uint8_t>{4, 4, 4});
  }

  SECTION("a flat patch gives quads")
  {
    // flat in z = 0, but curved within the plane, so no column is removed
    auto patch = patch3x3([](const int j, const int i) {
      return EngineVec3{float(j) * 32, float(i) * 32 + (j == 1 ? 16.0f : 0.0f), 0.0f};
    });
    patch.explicitSubdivisions = true;
    patch.horizontalSubdivisions = 4;
    patch.verticalSubdivisions = 1;

    const auto polygons = enginePatchCollisionPolygons(patch);
    REQUIRE(polygons);
    CHECK(polygons->width == 5);
    CHECK(polygons->height == 2);
    CHECK(polygons->polygonSizes == std::vector<std::uint8_t>{4, 4, 4, 4});
    CHECK(polygonsConsistent(*polygons));
    CHECK(std::all_of(polygons->points.begin(), polygons->points.end(), [](const auto& p) {
      return p[2] == 0.0f;
    }));
  }

  SECTION("a twisted cell gives two triangles")
  {
    // the bilinear surface (64u, 64v, 32uv): one cell whose fourth corner is 28 units off
    // the plane of the other three
    auto patch = patch3x3([](const int j, const int i) {
      const auto u = float(j) * 0.5f;
      const auto v = float(i) * 0.5f;
      return EngineVec3{64 * u, 64 * v, 32 * u * v};
    });
    patch.explicitSubdivisions = true;
    patch.horizontalSubdivisions = 1;
    patch.verticalSubdivisions = 1;

    const auto polygons = enginePatchCollisionPolygons(patch);
    REQUIRE(polygons);
    CHECK(polygons->width == 2);
    CHECK(polygons->height == 2);
    CHECK(polygons->polygonSizes == std::vector<std::uint8_t>{3, 3});
    // (v1 v2 v3) then (v1 v3 v4)
    CHECK(
      polygons->points
      == std::vector<EngineVec3>{
        {0, 0, 0}, {64, 0, 0}, {64, 64, 32}, {0, 0, 0}, {64, 64, 32}, {0, 64, 0}});
  }

  SECTION("a pinched cell (v1 == v2) gives only the (v1 v3 v4) triangle")
  {
    // the first row of control points collapsed to the origin, a cone's apex
    auto patch = patch3x3([](const int j, const int i) {
      return i == 0 ? EngineVec3{0, 0, 0} : EngineVec3{float(j) * 32, float(i) * 32, 0};
    });
    patch.explicitSubdivisions = true;
    patch.horizontalSubdivisions = 1;
    patch.verticalSubdivisions = 1;

    const auto polygons = enginePatchCollisionPolygons(patch);
    REQUIRE(polygons);
    CHECK(polygons->width == 2);
    CHECK(polygons->height == 2);
    CHECK(polygons->polygonSizes == std::vector<std::uint8_t>{3});
    CHECK(polygons->vertexNumbers == std::vector<int>{0, 3, 2});
    CHECK(
      polygons->points
      == std::vector<EngineVec3>{{0, 0, 0}, {64, 64, 0}, {0, 64, 0}});
  }

  SECTION("explicit collision is not held to the draw's 16-bit vertex limit")
  {
    // 9 × 9 control points at 64 × 64: 257 × 257 = 66,049 vertices before the linear
    // rows and columns go; the game collides with it, the draw path refuses it
    auto patch = EnginePatch{};
    patch.width = 9;
    patch.height = 9;
    for (auto i = 0; i < 9; ++i)
    {
      for (auto j = 0; j < 9; ++j)
      {
        patch.controlPoints.push_back(vertAt(
          float(j) * 32,
          float(i) * 32,
          (j % 2 == 1 ? 32.0f : 0.0f) + (i % 2 == 1 ? 32.0f : 0.0f),
          0,
          0));
      }
    }
    patch.explicitSubdivisions = true;
    patch.horizontalSubdivisions = 64;
    patch.verticalSubdivisions = 64;

    auto error = std::string{};
    CHECK_FALSE(engineSubdividePatch(patch, &error));
    CHECK(error.find("65535") != std::string::npos);

    error.clear();
    const auto polygons = enginePatchCollisionPolygons(patch, &error);
    REQUIRE(polygons);
    CHECK(error.empty());
    CHECK(polygons->width >= 2);
    CHECK(polygons->height >= 2);
    CHECK_FALSE(polygons->polygonSizes.empty());
    CHECK(polygonsConsistent(*polygons));

    // beyond the collision cap (99 × 99 at 64 × 64: 3,137 × 3,137) it is refused
    auto huge = EnginePatch{};
    huge.width = 99;
    huge.height = 99;
    huge.controlPoints.resize(99 * 99);
    huge.explicitSubdivisions = true;
    huge.horizontalSubdivisions = 64;
    huge.verticalSubdivisions = 64;
    error.clear();
    CHECK_FALSE(enginePatchCollisionPolygons(huge, &error));
    CHECK(error.find("1048576") != std::string::npos);
  }

  SECTION("a degenerate cell gives nothing")
  {
    // all nine points on one line
    auto patch = patch3x3([](const int j, const int i) {
      return EngineVec3{float(j + i) * 16, 0, 0};
    });
    patch.explicitSubdivisions = true;
    patch.horizontalSubdivisions = 1;
    patch.verticalSubdivisions = 1;

    const auto polygons = enginePatchCollisionPolygons(patch);
    REQUIRE(polygons);
    CHECK(polygons->polygonSizes.empty());
    CHECK(polygons->points.empty());
  }

  SECTION("the automatic path subdivides by 24 units, not the draw's 4")
  {
    // a large arc along the width: the middle column is 128 units off its span's
    // midpoint, a quarter of that after each halving (32, 8, 2): 24 units stops after two
    // levels of halving (4 spans, 9 columns), 4 units after three (8 spans, 17 columns);
    // the height is linear (2 rows once RemoveLinearColumnsRows has run)
    const auto patch = patch3x3([](const int j, const int i) {
      return EngineVec3{float(j) * 256, j == 1 ? 256.0f : 0.0f, float(i) * 64};
    });

    const auto polygons = enginePatchCollisionPolygons(patch);
    REQUIRE(polygons);
    CHECK(polygons->width == 9);
    CHECK(polygons->height == 2);
    CHECK(polygons->polygonSizes == std::vector<std::uint8_t>(8, 4));

    const auto surface = engineSubdividePatch(patch);
    REQUIRE(surface);
    CHECK(surface->verts.size() == 17u * 2u);

    // the automatic equivalent: the span along the width halved three times, 16 steps;
    // the height's only span is linear on the control points, so 1, not 2
    CHECK(enginePatchAutomaticSubdivisions(patch) == std::pair{16, 1});

    // its explicit subdivisions are ignored
    auto explicitPatch = patch;
    explicitPatch.explicitSubdivisions = true;
    explicitPatch.horizontalSubdivisions = 2;
    explicitPatch.verticalSubdivisions = 2;
    CHECK(enginePatchAutomaticSubdivisions(explicitPatch) == std::pair{16, 1});

    // the collision of the explicit patch follows its counts
    const auto explicitPolygons = enginePatchCollisionPolygons(explicitPatch);
    REQUIRE(explicitPolygons);
    CHECK(explicitPolygons->width == 3);
    CHECK(explicitPolygons->height == 2);
  }

  SECTION("the automatic equivalent takes the most curved span, not an average")
  {
    // 5 × 3: along the width a strongly curved span (the arc above: 16 steps) and a
    // straight one (2 steps); RemoveLinearColumnsRows leaves 17 + 1 columns, whose
    // average over the two surfaces would be 9
    auto patch = EnginePatch{};
    patch.width = 5;
    patch.height = 3;
    for (auto i = 0; i < 3; ++i)
    {
      for (auto j = 0; j < 5; ++j)
      {
        patch.controlPoints.push_back(vertAt(
          float(j) * 128,
          j == 1 ? 256.0f : 0.0f,
          float(i) * 64,
          float(j) * 0.25f,
          float(i) * 0.5f));
      }
    }
    CHECK(enginePatchAutomaticSubdivisions(patch) == std::pair{16, 1});

    // along the height of a 3 × 5: one span bent by 1 unit (not linear, not halved: 2)
    // and one straight; a direction with any span that is not linear keeps the rule
    auto bent = EnginePatch{};
    bent.width = 3;
    bent.height = 5;
    for (auto i = 0; i < 5; ++i)
    {
      for (auto j = 0; j < 3; ++j)
      {
        bent.controlPoints.push_back(vertAt(
          float(j) * 32,
          i == 1 ? 2.0f : 0.0f,
          float(i) * 32,
          float(j) * 0.5f,
          float(i) * 0.25f));
      }
    }
    CHECK(enginePatchAutomaticSubdivisions(bent) == std::pair{1, 2});

    const auto surface = engineSubdividePatch(patch);
    REQUIRE(surface);
    CHECK(surface->verts.size() == 18u * 2u);
  }

  SECTION("the automatic equivalent of a flat patch is 1 both ways")
  {
    const auto patch = patch3x3([](const int j, const int i) {
      return EngineVec3{float(j) * 32, float(i) * 32, 0};
    });
    CHECK(enginePatchAutomaticSubdivisions(patch) == std::pair{1, 1});

    // its collision is one quad of the corners
    const auto polygons = enginePatchCollisionPolygons(patch);
    REQUIRE(polygons);
    CHECK(polygons->width == 2);
    CHECK(polygons->height == 2);
    CHECK(polygons->polygonSizes == std::vector<std::uint8_t>{4});
  }

  SECTION("the bounds of engineSubdividePatch refuse a patch")
  {
    auto patch = patch3x3([](const int j, const int i) {
      return EngineVec3{float(j) * 32, j == 1 ? 16.0f : 0.0f, float(i) * 32};
    });

    auto error = std::string{};
    patch.explicitSubdivisions = true;
    patch.horizontalSubdivisions = 65;
    patch.verticalSubdivisions = 1;
    CHECK_FALSE(enginePatchCollisionPolygons(patch, &error));
    CHECK(error.find("1 to 64") != std::string::npos);
    // the automatic equivalent ignores the explicit counts
    CHECK(enginePatchAutomaticSubdivisions(patch));

    patch.horizontalSubdivisions = 0;
    error.clear();
    CHECK_FALSE(enginePatchCollisionPolygons(patch, &error));
    CHECK_FALSE(error.empty());

    auto huge = EnginePatch{};
    huge.width = 101;
    huge.height = 3;
    huge.controlPoints.resize(303);
    error.clear();
    CHECK_FALSE(enginePatchCollisionPolygons(huge, &error));
    CHECK_FALSE(error.empty());
    error.clear();
    CHECK_FALSE(enginePatchAutomaticSubdivisions(huge, &error));
    CHECK_FALSE(error.empty());

    auto mismatched = patch;
    mismatched.controlPoints.pop_back();
    CHECK_FALSE(enginePatchCollisionPolygons(mismatched));
    CHECK_FALSE(enginePatchAutomaticSubdivisions(mismatched));

    // V.3: the patch whose adaptive draw subdivision would never end (its midpoint stays
    // 8 units off at z = 1e8); scale times 8, it stays 64 units off, beyond error 24 too
    const auto endlessPatch = [](const float scale) {
      auto endless = EnginePatch{};
      endless.width = 3;
      endless.height = 3;
      for (auto i = 0; i < 3; ++i)
      {
        for (auto j = 0; j < 3; ++j)
        {
          endless.controlPoints.push_back(vertAt(
            scale * float(j) * 16,
            scale * float(i) * 16,
            scale * (1.0e8f + (j == 1 ? 16.0f : 0.0f)),
            0,
            0));
        }
      }
      return endless;
    };
    const auto endless = endlessPatch(1.0f);
    error.clear();
    CHECK_FALSE(enginePatchAutomaticSubdivisions(endless, &error));
    CHECK(error.find("never end") != std::string::npos);
    // error 24 does not split it at all: the collision bound is worked out for 24
    const auto [width24, height24] = patchSubdivisionBound(endless, 1000000, 576.0f);
    CHECK(width24 == 3);
    CHECK(height24 == 3);
    CHECK(enginePatchCollisionPolygons(endless));

    const auto endless8 = endlessPatch(8.0f);
    const auto [width8, height8] = patchSubdivisionBound(endless8, 1000000, 576.0f);
    CHECK(width8 * height8 > 1000000);
    error.clear();
    CHECK_FALSE(enginePatchCollisionPolygons(endless8, &error));
    CHECK(error.find("never end") != std::string::npos);
    static_cast<void>(drainEngineMessagesForThread(std::this_thread::get_id()));
  }

  SECTION("the draw path's bound is unchanged by the error parameter's default")
  {
    auto patch = patch3x3([](const int j, const int i) {
      return EngineVec3{float(j) * 256, j == 1 ? 256.0f : 0.0f, float(i) * 64};
    });
    CHECK(patchSubdivisionBound(patch, 1000000) == patchSubdivisionBound(patch, 1000000, 16.0f));
    CHECK(patchSubdivisionBound(patch, 1000000) == std::array<std::int64_t, 2>{17, 3});
    CHECK(patchSubdivisionBound(patch, 1000000, 576.0f) == std::array<std::int64_t, 2>{9, 3});
  }

  SECTION("vertex numbers are parallel to the points")
  {
    auto patch = patch3x3([](const int j, const int i) {
      return EngineVec3{
        float(j) * 32, (j == 1 ? 16.0f : 0.0f) + (i == 1 ? 16.0f : 0.0f), float(i) * 32};
    });
    patch.explicitSubdivisions = true;
    patch.horizontalSubdivisions = 3;
    patch.verticalSubdivisions = 2;
    const auto polygons = enginePatchCollisionPolygons(patch);
    REQUIRE(polygons);
    REQUIRE(polygons->vertexNumbers.size() == polygons->points.size());
    // cell (0, 0): v1 0, v2 1, v3 width + 1, v4 width
    CHECK(
      std::vector<int>(
        polygons->vertexNumbers.begin(), polygons->vertexNumbers.begin() + 4)
      == std::vector<int>{0, 1, 5, 4});
    // equal numbers, equal points
    for (auto a = std::size_t{0}; a < polygons->points.size(); ++a)
    {
      for (auto b = std::size_t{0}; b < polygons->points.size(); ++b)
      {
        if (polygons->vertexNumbers[a] == polygons->vertexNumbers[b])
        {
          CHECK(polygons->points[a] == polygons->points[b]);
        }
      }
    }
  }
}

TEST_CASE("EngineGeometry: triangle cleanup and tangents")
{
  // two triangles of a quad, and a degenerate one
  auto verts = std::vector<EngineDrawVert>{
    vertAt(0, 0, 0, 0, 0),
    vertAt(0, 32, 0, 0, 1),
    vertAt(32, 32, 0, 1, 1),
    vertAt(32, 0, 0, 1, 0),
  };
  const auto indexes = std::vector<std::uint16_t>{0, 1, 2, 0, 2, 3, 0, 0, 1};

  SECTION("without normals: degenerates removed, tangents set")
  {
    const auto result =
      engineCleanupTriangles(verts, indexes, EngineTangentPath::WithoutNormals);
    REQUIRE(result);
    CHECK(result->indexes.size() == 6u);
    // s grows with x: the tangent is +x
    const auto tangent = engineTangent(result->verts[0]);
    CHECK(tangent[0] > 0.99f);
    CHECK(int(result->verts[0].tangent[0]) == 255);
    // the pool's thread drains what the copy reported
    static_cast<void>(drainEngineMessagesForThread(std::this_thread::get_id()));
  }

  SECTION("unsmoothed: dominant triangles derive the normals too")
  {
    const auto result =
      engineCleanupTriangles(verts, indexes, EngineTangentPath::Unsmoothed);
    REQUIRE(result);
    const auto normal = engineNormal(result->verts[0]);
    CHECK(std::abs(std::abs(normal[2]) - 1.0f) < 0.01f);
    static_cast<void>(drainEngineMessagesForThread(std::this_thread::get_id()));
  }

  SECTION("LP7.1a (D135, P7.16): mikktspace runs the copied MikkTSpace, no failure")
  {
    static_cast<void>(drainEngineMessagesForThread(std::this_thread::get_id()));
    const auto mikk =
      engineCleanupTriangles(verts, indexes, EngineTangentPath::Mikktspace);
    const auto messages = drainEngineMessagesForThread(std::this_thread::get_id());
    const auto plain =
      engineCleanupTriangles(verts, indexes, EngineTangentPath::WithoutNormals);
    static_cast<void>(drainEngineMessagesForThread(std::this_thread::get_id()));
    REQUIRE(mikk);
    REQUIRE(plain);
    CHECK(mikk->indexes == plain->indexes);
    REQUIRE(mikk->verts.size() == plain->verts.size());
    for (std::size_t i = 0; i < mikk->verts.size(); ++i)
    {
      // MikkTSpace writes the tangent and its sign only
      CHECK(mikk->verts[i].xyz == plain->verts[i].xyz);
      CHECK(mikk->verts[i].st == plain->verts[i].st);
      CHECK(mikk->verts[i].normal == plain->verts[i].normal);
    }
    CHECK(std::ranges::none_of(messages, [](const DeclMessage& m) {
      return m.text.find("Mikkelsen tangent space calculation failed")
             != std::string::npos;
    }));
  }

  SECTION("an index out of range is refused")
  {
    CHECK_FALSE(engineCleanupTriangles(
      verts, std::vector<std::uint16_t>{0, 1, 9}, EngineTangentPath::WithoutNormals));
  }

  SECTION("reversed copies flip the normals and the winding")
  {
    const auto reversed =
      engineReverseTriangles(verts, std::vector<std::uint16_t>{0, 1, 2});
    CHECK(reversed.indexes == std::vector<std::uint16_t>{1, 0, 2});
    CHECK(engineNormal(reversed.verts[0])[2] < -0.99f);
  }

  SECTION("C24: two threads run the copies at once")
  {
    const auto run = [&] {
      auto count = 0;
      for (auto i = 0; i < 200; ++i)
      {
        if (engineCleanupTriangles(verts, indexes, EngineTangentPath::WithoutNormals))
        {
          ++count;
        }
      }
      static_cast<void>(drainEngineMessagesForThread(std::this_thread::get_id()));
      return count;
    };
    auto a = std::async(std::launch::async, run);
    auto b = std::async(std::launch::async, run);
    CHECK(a.get() == 200);
    CHECK(b.get() == 200);
  }
}

TEST_CASE("EngineGeometry: the portal flow's winding and plane helpers (LP4.0, C32.3)")
{
  // a square in the plane z = 0, wound as GetPlane gives +z
  const auto square =
    std::vector<EngineVec3>{{0, 0, 0}, {0, 10, 0}, {10, 10, 0}, {10, 0, 0}};

  SECTION("GetPlane of a square and of its Reverse()")
  {
    const auto plane = engineWindingPlane(square);
    REQUIRE(plane);
    // ( p1 - centre ) x ( p0 - centre ) = ( 0 0 50 ), normalised, through p0
    CHECK(plane->a == 0.0f);
    CHECK(plane->b == 0.0f);
    CHECK(plane->c == 1.0f);
    CHECK(plane->d == 0.0f);
    const auto reversed = engineReverseWinding(square);
    REQUIRE(reversed);
    CHECK(
      *reversed
      == std::vector<EngineVec3>{{10, 0, 0}, {10, 10, 0}, {0, 10, 0}, {0, 0, 0}});
    const auto back = engineWindingPlane(*reversed);
    REQUIRE(back);
    CHECK(back->a == 0.0f);
    CHECK(back->b == 0.0f);
    CHECK(back->c == -1.0f);
    CHECK(back->d == 0.0f);
  }

  SECTION("ClipInPlace with epsilon 0 keeps the front")
  {
    // the plane x = 5 through the middle: two corners behind, two split points added
    // (on the plane: the axial normal takes its distance exactly)
    const auto half = engineClipWindingInPlace(square, EnginePlane{1, 0, 0, -5}, 0.0f);
    REQUIRE(half);
    CHECK(
      *half == std::vector<EngineVec3>{{5, 10, 0}, {10, 10, 0}, {10, 0, 0}, {5, 0, 0}});
    // a plane that misses it, every point in front: unchanged
    const auto whole = engineClipWindingInPlace(square, EnginePlane{1, 0, 0, 5}, 0.0f);
    REQUIRE(whole);
    CHECK(*whole == square);
    // points on the plane are on, not behind: nothing behind, unchanged
    const auto touching = engineClipWindingInPlace(square, EnginePlane{1, 0, 0, 0}, 0.0f);
    REQUIRE(touching);
    CHECK(*touching == square);
    // a plane the square lies behind: nothing in front, the winding is emptied
    CHECK_FALSE(engineClipWindingInPlace(square, EnginePlane{-1, 0, 0, -20}, 0.0f));
    // a skew plane cuts a corner off: one point more
    const auto corner = engineClipWindingInPlace(
      square, EnginePlane{-0.70710677f, -0.70710677f, 0, 12.0f}, 0.0f);
    REQUIRE(corner);
    CHECK(corner->size() == 5u);
  }

  SECTION("a winding beyond MaxClipWindingPoints is not clipped")
  {
    auto many = std::vector<EngineVec3>{};
    for (auto i = 0; i <= engineBounds::MaxClipWindingPoints; ++i)
    {
      const auto angle =
        6.2831853f * float(i) / float(engineBounds::MaxClipWindingPoints + 1);
      many.push_back({std::cos(angle) * 10.0f, std::sin(angle) * 10.0f, 0.0f});
    }
    const auto kept = engineClipWindingInPlace(many, EnginePlane{-1, 0, 0, -20}, 0.0f);
    REQUIRE(kept);
    CHECK(*kept == many);
    // at the bound itself the copy clips
    many.pop_back();
    CHECK_FALSE(engineClipWindingInPlace(many, EnginePlane{-1, 0, 0, -20}, 0.0f));
  }

  SECTION("an edge plane through the origin, and a degenerate one")
  {
    // Cross( origin - w[1], origin - w[0] ) for the edge (10 0 0) to (10 10 0) seen from
    // the origin: ( 0 0 -100 ), normalised, through the origin
    const auto origin = EngineVec3{0, 0, 0};
    const auto plane =
      enginePlaneFromCrossThroughPoint({-10, -10, 0}, {-10, 0, 0}, origin);
    REQUIRE(plane);
    CHECK(plane->a == 0.0f);
    CHECK(plane->b == 0.0f);
    CHECK(plane->c == -1.0f);
    CHECK(plane->d == 0.0f);
    // through another point: d = -( n · p )
    const auto shifted =
      enginePlaneFromCrossThroughPoint({-10, -10, 0}, {-10, 0, 0}, {0, 0, 4});
    REQUIRE(shifted);
    CHECK(shifted->d == 4.0f);
    // parallel vectors: Normalize() gives a length below 0.01, the plane is skipped
    CHECK_FALSE(enginePlaneFromCrossThroughPoint({2, 0, 0}, {1, 0, 0}, origin));
    CHECK_FALSE(enginePlaneFromCrossThroughPoint({0.05f, 0, 0}, {0, 0.05f, 0}, origin));
    CHECK(enginePlaneFromCrossThroughPoint({0.2f, 0, 0}, {0, 0.2f, 0}, origin));
    // idPlane::Distance
    CHECK(enginePlaneDistance(EnginePlane{0, 0, 1, -2}, {5, 5, 7}) == 5.0f);
  }
}

namespace
{

// a patch of width × height control points, [i·width + j] with i along the height and j
// along the width, its positions from position(j, i)
template <typename Position>
EnginePatch enginePatch(const int width, const int height, const Position& position)
{
  auto patch = EnginePatch{};
  patch.width = width;
  patch.height = height;
  for (auto i = 0; i < height; ++i)
  {
    for (auto j = 0; j < width; ++j)
    {
      const auto p = position(j, i);
      patch.controlPoints.push_back(vertAt(
        p[0], p[1], p[2], float(j) / float(width - 1), float(i) / float(height - 1)));
    }
  }
  return patch;
}

// the quadratic Bezier surface of the patch at parameters over the whole patch, in doubles
std::array<double, 3> evaluateEnginePatch(
  const EnginePatch& patch, const double widthParam, const double heightParam)
{
  const auto local = [](const double param, const int side) {
    const auto spans = (side - 1) / 2;
    const auto scaled = param * double(spans);
    const auto span = std::min(int(scaled), spans - 1);
    return std::pair{span, scaled - double(span)};
  };
  const auto [spanW, u] = local(widthParam, patch.width);
  const auto [spanH, v] = local(heightParam, patch.height);
  const auto bernstein = [](const double t) {
    return std::array<double, 3>{(1 - t) * (1 - t), 2 * t * (1 - t), t * t};
  };
  const auto bu = bernstein(u);
  const auto bv = bernstein(v);
  auto result = std::array<double, 3>{0, 0, 0};
  for (auto a = 0; a < 3; ++a)
  {
    for (auto b = 0; b < 3; ++b)
    {
      const auto& xyz =
        patch.controlPoints[std::size_t((2 * spanH + a) * patch.width + 2 * spanW + b)].xyz;
      for (auto k = 0; k < 3; ++k)
      {
        result[std::size_t(k)] += bv[std::size_t(a)] * bu[std::size_t(b)] * double(xyz[std::size_t(k)]);
      }
    }
  }
  return result;
}

/**
 * The transcription against the copy: the same vertex positions, bit for bit, as
 * engineSubdividePatch's Subdivide(4, 4, -1, true); one parameter per column and row,
 * ascending from 0 to 1; each vertex the surface at its parameter pair.
 */
void checkTracked(const EnginePatch& patch)
{
  auto positions = std::vector<EngineVec3>{};
  auto error = std::string{};
  const auto params = enginePatchAutomaticParameters(patch, &error, &positions);
  INFO(error);
  REQUIRE(params);
  auto automatic = patch;
  automatic.explicitSubdivisions = false;
  const auto surface = engineSubdividePatch(automatic);
  REQUIRE(surface);

  const auto width = params->widthParams.size();
  const auto height = params->heightParams.size();
  CHECK(width >= 2u);
  CHECK(height >= 2u);
  REQUIRE(positions.size() == width * height);
  REQUIRE(surface->verts.size() == positions.size());
  auto mismatches = 0;
  for (auto i = std::size_t{0}; i < positions.size(); ++i)
  {
    mismatches += positions[i] == surface->verts[i].xyz ? 0 : 1;
  }
  CHECK(mismatches == 0);

  for (const auto* list : {&params->widthParams, &params->heightParams})
  {
    CHECK(list->front() == 0.0);
    CHECK(list->back() == 1.0);
    CHECK(std::is_sorted(list->begin(), list->end()));
    CHECK(std::adjacent_find(list->begin(), list->end()) == list->end());
  }

  auto worst = 0.0;
  for (auto row = std::size_t{0}; row < height; ++row)
  {
    for (auto col = std::size_t{0}; col < width; ++col)
    {
      const auto expected =
        evaluateEnginePatch(patch, params->widthParams[col], params->heightParams[row]);
      const auto& actual = positions[row * width + col];
      for (auto k = std::size_t{0}; k < 3; ++k)
      {
        const auto scale = std::max(1.0, std::abs(expected[k]));
        worst = std::max(worst, std::abs(double(actual[k]) - expected[k]) / scale);
      }
    }
  }
  // float lerps of float control points: a few ulps relative to the coordinates
  CHECK(worst < 1e-5);
}

} // namespace

TEST_CASE("EngineGeometry: the game's automatic cut, tracked (patch-grid)")
{
  SECTION("generated patches")
  {
    // flat: every inner column and row removed
    const auto flat = enginePatch(
      3, 3, [](const int j, const int i) { return EngineVec3{float(j) * 64, float(i) * 64, 0}; });
    checkTracked(flat);
    const auto flatParams = enginePatchAutomaticParameters(flat);
    REQUIRE(flatParams);
    CHECK(flatParams->widthParams == std::vector<double>{0.0, 1.0});
    CHECK(flatParams->heightParams == std::vector<double>{0.0, 1.0});

    // an arch: bent along the width, straight along the height
    const auto arch = enginePatch(3, 3, [](const int j, const int i) {
      const auto x = std::array<float, 3>{0, 0, 128}[std::size_t(j)];
      const auto z = std::array<float, 3>{0, 128, 128}[std::size_t(j)];
      return EngineVec3{x, float(i) * 64, z};
    });
    checkTracked(arch);
    const auto archParams = enginePatchAutomaticParameters(arch);
    REQUIRE(archParams);
    CHECK(archParams->widthParams.size() > 2u);
    CHECK(archParams->heightParams == std::vector<double>{0.0, 1.0});

    // bumpy 5 × 5
    checkTracked(enginePatch(5, 5, [](const int j, const int i) {
      return EngineVec3{
        float(j) * 48, float(i) * 48, float((j * 7 + i * 13) % 5) * 12.0f - 24.0f};
    }));

    // mixed: along the width one bent span and one straight one
    checkTracked(enginePatch(5, 3, [](const int j, const int i) {
      return EngineVec3{float(j) * 128, j == 1 ? 256.0f : 0.0f, float(i) * 64};
    }));

    // pinched: the first row collapsed to a point (a cone's apex)
    checkTracked(enginePatch(5, 5, [](const int j, const int i) {
      if (i == 0)
      {
        return EngineVec3{0, 0, 96};
      }
      const auto angle = float(j) * 0.785398f;
      const auto radius = float(i) * 32;
      return EngineVec3{radius * std::cos(angle), radius * std::sin(angle), 96 - float(i) * 24};
    }));

    // the explicit counts are ignored
    auto explicitArch = arch;
    explicitArch.explicitSubdivisions = true;
    explicitArch.horizontalSubdivisions = 2;
    explicitArch.verticalSubdivisions = 2;
    const auto explicitParams = enginePatchAutomaticParameters(explicitArch);
    REQUIRE(explicitParams);
    CHECK(explicitParams->widthParams == archParams->widthParams);
  }

  SECTION("the goldens' patches")
  {
    const auto snapshot =
      snapshotOfMapText(readTextFile(litFixtureFolder() / "maps" / "lp1b_geometry.map"));
    auto count = 0;
    for (const auto& sp : snapshot.patches)
    {
      auto patch = EnginePatch{};
      patch.width = int(sp.rows);
      patch.height = int(sp.columns);
      patch.controlPoints.resize(sp.controlPoints.count);
      for (auto r = 0u; r < sp.rows; ++r)
      {
        for (auto c = 0u; c < sp.columns; ++c)
        {
          const auto& p = snapshot.controlPoints[sp.controlPoints.first + r * sp.columns + c];
          auto vert = engineClearedVert();
          vert.xyz = {float(p[0]), float(p[1]), float(p[2])};
          engineSetTexCoord(vert, float(p[3]), float(p[4]));
          patch.controlPoints[c * sp.rows + r] = vert;
        }
      }
      checkTracked(patch);
      ++count;
    }
    CHECK(count > 0);
    static_cast<void>(drainEngineMessagesForThread(std::this_thread::get_id()));
  }

  SECTION("refusals")
  {
    auto error = std::string{};
    const auto even = enginePatch(
      4, 3, [](const int j, const int i) { return EngineVec3{float(j), float(i), 0}; });
    CHECK_FALSE(enginePatchAutomaticParameters(even, &error));
    CHECK(error.find("odd") != std::string::npos);

    // V.3: an adaptive subdivision that would never end
    const auto endless = enginePatch(3, 3, [](const int j, const int i) {
      return EngineVec3{float(j) * 16, float(i) * 16, 1.0e8f + (j == 1 ? 16.0f : 0.0f)};
    });
    error.clear();
    CHECK_FALSE(enginePatchAutomaticParameters(endless, &error));
    CHECK(error.find("never end") != std::string::npos);
    static_cast<void>(drainEngineMessagesForThread(std::this_thread::get_id()));
  }
}

} // namespace tb::lit

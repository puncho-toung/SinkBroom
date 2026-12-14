/*
 Copyright (C) 2021 Kristian Duske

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
#include "mdl/CatchConfig.h"
#include "mdl/EditorContext.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"

#include "kd/contracts.h"

#include "vm/approx.h"
#include "vm/vec.h"

#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <thread>
#include <tuple>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_range_equals.hpp>

namespace vm
{

template <>
class approx<tb::mdl::PatchGrid::Point>
{
private:
  using GP = tb::mdl::PatchGrid::Point;
  const GP m_value;
  const double m_epsilon;

public:
  constexpr explicit approx(const GP value, const double epsilon)
    : m_value{value}
    , m_epsilon{epsilon}
  {
    contract_pre(epsilon >= double(0));
  }
  constexpr explicit approx(const GP value)
    : approx{value, constants<double>::almost_zero()}
  {
  }

  constexpr std::strong_ordering operator<=>(const GP& rhs) const
  {
    if (const auto cmp = approx<vec3d>{m_value.position, m_epsilon} <=> rhs.position;
        cmp != 0)
    {
      return cmp;
    }

    if (const auto cmp = approx<vec2d>{m_value.uvCoords, m_epsilon} <=> rhs.uvCoords;
        cmp != 0)
    {
      return cmp;
    }

    return approx<vec3d>{m_value.normal, m_epsilon} <=> rhs.normal;
  }

  constexpr bool operator==(const GP& rhs) const { return *this <=> rhs == 0; }

  friend std::ostream& operator<<(std::ostream& str, const approx<GP>& a)
  {
    str << a.m_value;
    return str;
  }
};

} // namespace vm

namespace tb::mdl
{
using namespace Catch::Matchers;

TEST_CASE("computeGridNormals")
{
  using CP = BezierPatch::Point;

  const auto checkAllNormalsFiniteUnit = [](const PatchGrid& grid) {
    for (const auto& pt : grid.points)
    {
      CHECK(std::isfinite(pt.normal.x()));
      CHECK(std::isfinite(pt.normal.y()));
      CHECK(std::isfinite(pt.normal.z()));
      CHECK(vm::length(pt.normal) == vm::approx{1.0, 1e-4});
    }
  };

  SECTION("degenerate triangle tile with collapsed bottom row produces outward +Z normals")
  {
    // c0=(0,64,0), c1=(64,64,0), c2=c3=(32,0,0) -> outward normal is +Z
    const auto patch = BezierPatch{
      3,
      3,
      {
        CP{0.0, 64.0, 0.0, 0.0, 0.0},
        CP{32.0, 64.0, 0.0, 0.5, 0.0},
        CP{64.0, 64.0, 0.0, 1.0, 0.0},
        CP{16.0, 32.0, 0.0, 0.25, 0.5},
        CP{32.0, 32.0, 0.0, 0.5, 0.5},
        CP{48.0, 32.0, 0.0, 0.75, 0.5},
        CP{32.0, 0.0, 0.0, 0.5, 1.0},
        CP{32.0, 0.0, 0.0, 0.5, 1.0},
        CP{32.0, 0.0, 0.0, 0.5, 1.0},
      },
      "material"};

    const auto grid = makePatchGrid(patch, 3u);
    checkAllNormalsFiniteUnit(grid);
    for (const auto& pt : grid.points)
    {
      CHECK(pt.normal == vm::approx{vm::vec3d{0.0, 0.0, 1.0}, 1e-4});
    }
  }

  SECTION("cone apex row and folded 180-degree seam never produce NaN normals")
  {
    // Folded double-sided sheet where top and bottom edges coincide with opposing normals
    const auto folded = BezierPatch{
      5,
      3,
      {
        CP{0.0, 0.0, 0.0, 0.0, 0.0},
        CP{32.0, 0.0, 0.0, 0.5, 0.0},
        CP{64.0, 0.0, 0.0, 1.0, 0.0},
        CP{0.0, 32.0, 0.0, 0.0, 0.25},
        CP{32.0, 32.0, 0.0, 0.5, 0.25},
        CP{64.0, 32.0, 0.0, 1.0, 0.25},
        CP{0.0, 64.0, 0.0, 0.0, 0.5},
        CP{32.0, 64.0, 0.0, 0.5, 0.5},
        CP{64.0, 64.0, 0.0, 1.0, 0.5},
        CP{0.0, 32.0, 0.0, 0.0, 0.75},
        CP{32.0, 32.0, 0.0, 0.5, 0.75},
        CP{64.0, 32.0, 0.0, 1.0, 0.75},
        CP{0.0, 0.0, 0.0, 0.0, 1.0},
        CP{32.0, 0.0, 0.0, 0.5, 1.0},
        CP{64.0, 0.0, 0.0, 1.0, 1.0},
      },
      "material"};

    const auto grid = makePatchGrid(folded, 2u);
    checkAllNormalsFiniteUnit(grid);
  }
}

TEST_CASE("makePatchGrid")
{
  using CP = BezierPatch::Point;
  using GP = PatchGrid::Point;
  using T = std::tuple<size_t, size_t, size_t, std::vector<CP>, std::vector<GP>>;

  // clang-format off
  const auto 
  [r, c, sd, 
    controlPoints, 
    expectedPoints] = GENERATE(values<T>({
  {3, 3, 0, // flat surface on XY plane
    {CP{0.0, 2.0, 0.0, 0.0, 0.0}, CP{1.0, 2.0, 0.0, 0.5, 0.0}, CP{2.0, 2.0, 0.0, 1.0, 0.0},
    CP{0.0, 1.0, 0.0, 0.0, 0.5}, CP{1.0, 1.0, 0.0, 0.5, 0.5}, CP{2.0, 1.0, 0.0, 1.0, 0.5},
    CP{0.0, 0.0, 0.0, 0.0, 1.0}, CP{1.0, 0.0, 0.0, 0.5, 1.0}, CP{2.0, 0.0, 0.0, 1.0, 1.0}, },
    {GP{{0.0, 2.0, 0.0}, {0.0, 0.0}, {0.0, 0.0, 1.0}}, GP{{2.0, 2.0, 0.0}, {1.0, 0.0}, {0.0, 0.0, 1.0}},
    GP{{0.0, 0.0, 0.0}, {0.0, 1.0}, {0.0, 0.0, 1.0}}, GP{{2.0, 0.0, 0.0}, {1.0, 1.0}, {0.0, 0.0, 1.0}}}},
  {3, 3, 0, // hill surface bulging towards +Z
    {CP{0.0, 2.0, 0.0, 0.0, 0.0}, CP{1.0, 2.0, 0.0, 0.5, 0.0}, CP{2.0, 2.0, 0.0, 1.0, 0.0},
    CP{0.0, 1.0, 0.0, 0.0, 0.5}, CP{1.0, 1.0, 4.0, 0.5, 0.5}, CP{2.0, 1.0, 0.0, 1.0, 0.5},
    CP{0.0, 0.0, 0.0, 0.0, 1.0}, CP{1.0, 0.0, 0.0, 0.5, 1.0}, CP{2.0, 0.0, 0.0, 1.0, 1.0}, },
    {GP{{0.0, 2.0, 0.0}, {0.0, 0.0}, {0.0, 0.0, 1.0}}, GP{{2.0, 2.0, 0.0}, {1.0, 0.0}, {0.0, 0.0, 1.0}},
    GP{{0.0, 0.0, 0.0}, {0.0, 1.0}, {0.0, 0.0, 1.0}}, GP{{2.0, 0.0, 0.0}, {1.0, 1.0}, {0.0, 0.0, 1.0}}}},
  {3, 3, 1, // flat surface on XY plane
    {CP{0.0, 2.0, 0.0, 0.0, 0.0}, CP{1.0, 2.0, 0.0, 0.5, 0.0}, CP{2.0, 2.0, 0.0, 1.0, 0.0},
    CP{0.0, 1.0, 0.0, 0.0, 0.5}, CP{1.0, 1.0, 0.0, 0.5, 0.5}, CP{2.0, 1.0, 0.0, 1.0, 0.5},
    CP{0.0, 0.0, 0.0, 0.0, 1.0}, CP{1.0, 0.0, 0.0, 0.5, 1.0}, CP{2.0, 0.0, 0.0, 1.0, 1.0}, },
    {GP{{0.0, 2.0, 0.0}, {0.0, 0.0}, {0.0, 0.0, 1.0}}, GP{{1.0, 2.0, 0.0}, {0.5, 0.0}, {0.0, 0.0, 1.0}}, GP{{2.0, 2.0, 0.0}, {1.0, 0.0}, {0.0, 0.0, 1.0}},
    GP{{0.0, 1.0, 0.0}, {0.0, 0.5}, {0.0, 0.0, 1.0}}, GP{{1.0, 1.0, 0.0}, {0.5, 0.5}, {0.0, 0.0, 1.0}}, GP{{2.0, 1.0, 0.0}, {1.0, 0.5}, {0.0, 0.0, 1.0}},
    GP{{0.0, 0.0, 0.0}, {0.0, 1.0}, {0.0, 0.0, 1.0}}, GP{{1.0, 0.0, 0.0}, {0.5, 1.0}, {0.0, 0.0, 1.0}}, GP{{2.0, 0.0, 0.0}, {1.0, 1.0}, {0.0, 0.0, 1.0}}}},
  {3, 3, 1, // hill surface bulging towards +Z
    {CP{0.0, 2.0, 0.0, 0.0, 0.0}, CP{1.0, 2.0, 0.0, 0.5, 0.0}, CP{2.0, 2.0, 0.0, 1.0, 0.0},
    CP{0.0, 1.0, 0.0, 0.0, 0.5}, CP{1.0, 1.0, 4.0, 0.5, 0.5}, CP{2.0, 1.0, 0.0, 1.0, 0.5},
    CP{0.0, 0.0, 0.0, 0.0, 1.0}, CP{1.0, 0.0, 0.0, 0.5, 1.0}, CP{2.0, 0.0, 0.0, 1.0, 1.0}, },
    {GP{{0.0, 2.0, 0.0}, {0.0, 0.0}, {0.0, 0.0, 1.0}}, GP{{1.0, 2.0, 0.0}, {0.5, 0.0}, {0.0, 0.707107, 0.707107}}, GP{{2.0, 2.0, 0.0}, {1.0, 0.0}, {0.0, 0.0, 1.0}},
    GP{{0.0, 1.0, 0.0}, {0.0, 0.5}, {-0.707107, 0.0, 0.707107}}, GP{{1.0, 1.0, 1.0}, {0.5, 0.5}, {0.0, 0.0, 1.0}}, GP{{2.0, 1.0, 0.0}, {1.0, 0.5}, {0.707107, 0.0, 0.707107}},
    GP{{0.0, 0.0, 0.0}, {0.0, 1.0}, {0.0, 0.0, 1.0}}, GP{{1.0, 0.0, 0.0}, {0.5, 1.0}, {0.0, -0.707107, 0.707107}}, GP{{2.0, 0.0, 0.0}, {1.0, 1.0}, {0.0, 0.0, 1.0}}}},
  {5, 3, 1, // flat surface on XY plane with 5 rows
    {CP{0.0, 2.0, 0.0, 0.0, 0.0 }, CP{1.0, 2.0, 0.0, 0.5, 0.0 }, CP{2.0, 2.0, 0.0, 1.0, 0.0 },
    CP{0.0, 1.5, 0.0, 0.0, 0.25}, CP{1.0, 1.5, 0.0, 0.5, 0.25}, CP{2.0, 1.5, 0.0, 1.0, 0.25},
    CP{0.0, 1.0, 0.0, 0.0, 0.5 }, CP{1.0, 1.0, 0.0, 0.5, 0.5 }, CP{2.0, 1.0, 0.0, 1.0, 0.5 },
    CP{0.0, 0.5, 0.0, 0.0, 0.75}, CP{1.0, 0.5, 0.0, 0.5, 0.75}, CP{2.0, 0.5, 0.0, 1.0, 0.75},
    CP{0.0, 0.0, 0.0, 0.0, 1.0 }, CP{1.0, 0.0, 0.0, 0.5, 1.0 }, CP{2.0, 0.0, 0.0, 1.0, 1.0 }, },
    {GP{{0.0, 2.0, 0.0}, {0.0, 0.0 }, {0.0, 0.0, 1.0}}, GP{{1.0, 2.0, 0.0}, {0.5, 0.0 }, {0.0, 0.0, 1.0}}, GP{{2.0, 2.0, 0.0}, {1.0, 0.0 }, {0.0, 0.0, 1.0}},
    GP{{0.0, 1.5, 0.0}, {0.0, 0.25}, {0.0, 0.0, 1.0}}, GP{{1.0, 1.5, 0.0}, {0.5, 0.25}, {0.0, 0.0, 1.0}}, GP{{2.0, 1.5, 0.0}, {1.0, 0.25}, {0.0, 0.0, 1.0}},
    GP{{0.0, 1.0, 0.0}, {0.0, 0.5 }, {0.0, 0.0, 1.0}}, GP{{1.0, 1.0, 0.0}, {0.5, 0.5 }, {0.0, 0.0, 1.0}}, GP{{2.0, 1.0, 0.0}, {1.0, 0.5 }, {0.0, 0.0, 1.0}},
    GP{{0.0, 0.5, 0.0}, {0.0, 0.75}, {0.0, 0.0, 1.0}}, GP{{1.0, 0.5, 0.0}, {0.5, 0.75}, {0.0, 0.0, 1.0}}, GP{{2.0, 0.5, 0.0}, {1.0, 0.75}, {0.0, 0.0, 1.0}},
    GP{{0.0, 0.0, 0.0}, {0.0, 1.0 }, {0.0, 0.0, 1.0}}, GP{{1.0, 0.0, 0.0}, {0.5, 1.0 }, {0.0, 0.0, 1.0}}, GP{{2.0, 0.0, 0.0}, {1.0, 1.0 }, {0.0, 0.0, 1.0}}}},
  {9, 3, 1, // cylinder
    {CP{-1.0,  0.0,  1.0, 0.0, 0.0  }, CP{-1.0,  0.0,  0.0, 0.5, 0.0  }, CP{-1.0,  0.0, -1.0, 1.0, 0.0  },
    CP{-1.0,  1.0,  1.0, 0.0, 0.125}, CP{-1.0,  1.0,  0.0, 0.5, 0.125}, CP{-1.0,  1.0, -1.0, 1.0, 0.125},
    CP{ 0.0,  1.0,  1.0, 0.0, 0.25 }, CP{ 0.0,  1.0,  0.0, 0.5, 0.25 }, CP{ 0.0,  1.0, -1.0, 1.0, 0.25 },
    CP{ 1.0,  1.0,  1.0, 0.0, 0.375}, CP{ 1.0,  1.0,  0.0, 0.5, 0.375}, CP{ 1.0,  1.0, -1.0, 1.0, 0.375},
    CP{ 1.0,  0.0,  1.0, 0.0, 0.5  }, CP{ 1.0,  0.0,  0.0, 0.5, 0.5  }, CP{ 1.0,  0.0, -1.0, 1.0, 0.5  },
    CP{ 1.0, -1.0,  1.0, 0.0, 0.625}, CP{ 1.0, -1.0,  0.0, 0.5, 0.625}, CP{ 1.0, -1.0, -1.0, 1.0, 0.625},
    CP{ 0.0, -1.0,  1.0, 0.0, 0.75 }, CP{ 0.0, -1.0,  0.0, 0.5, 0.75 }, CP{ 0.0, -1.0, -1.0, 1.0, 0.75 },
    CP{-1.0, -1.0,  1.0, 0.0, 0.875}, CP{-1.0, -1.0,  0.0, 0.5, 0.875}, CP{-1.0, -1.0, -1.0, 1.0, 0.875},
    CP{-1.0,  0.0,  1.0, 0.0, 1.0  }, CP{-1.0,  0.0,  0.0, 0.5, 1.0  }, CP{-1.0,  0.0, -1.0, 1.0, 1.0  }},
    {GP{{-1.0,   0.0,   1.0}, {0.0, 0.0  }, {-1.0,       0.0,      0.0}}, GP{{-1.0,   0.0,  0.0}, {0.5, 0.0  }, {-1.0,       0.0,      0.0}}, GP{{-1.0,   0.0,  -1.0}, {1.0, 0.0  }, {-1.0,       0.0,      0.0}},
    GP{{-0.75,  0.75,  1.0}, {0.0, 0.125}, {-0.707107,  0.707107, 0.0}}, GP{{-0.75,  0.75, 0.0}, {0.5, 0.125}, {-0.707107,  0.707107, 0.0}}, GP{{-0.75,  0.75, -1.0}, {1.0, 0.125}, {-0.707107,  0.707107, 0.0}},
    GP{{ 0.0,   1.0,   1.0}, {0.0, 0.25 }, { 0.0,       1.0,      0.0}}, GP{{ 0.0,   1.0,  0.0}, {0.5, 0.25 }, { 0.0,       1.0,      0.0}}, GP{{ 0.0,   1.0,  -1.0}, {1.0, 0.25 }, { 0.0,       1.0,      0.0}},
    GP{{ 0.75,  0.75,  1.0}, {0.0, 0.375}, { 0.707107,  0.707107, 0.0}}, GP{{ 0.75,  0.75, 0.0}, {0.5, 0.375}, { 0.707107,  0.707107, 0.0}}, GP{{ 0.75,  0.75, -1.0}, {1.0, 0.375}, { 0.707107,  0.707107, 0.0}},
    GP{{ 1.0,   0.0,   1.0}, {0.0, 0.5  }, { 1.0,       0.0,      0.0}}, GP{{ 1.0,   0.0,  0.0}, {0.5, 0.5  }, { 1.0,       0.0,      0.0}}, GP{{ 1.0,   0.0,  -1.0}, {1.0, 0.5  }, { 1.0,       0.0,      0.0}},
    GP{{ 0.75, -0.75,  1.0}, {0.0, 0.625}, { 0.707107, -0.707107, 0.0}}, GP{{ 0.75, -0.75, 0.0}, {0.5, 0.625}, { 0.707107, -0.707107, 0.0}}, GP{{ 0.75, -0.75, -1.0}, {1.0, 0.625}, { 0.707107, -0.707107, 0.0}},
    GP{{ 0.0,  -1.0,   1.0}, {0.0, 0.75 }, { 0.0,      -1.0,      0.0}}, GP{{ 0.0,  -1.0,  0.0}, {0.5, 0.75 }, { 0.0,      -1.0,      0.0}}, GP{{ 0.0,  -1.0,  -1.0}, {1.0, 0.75 }, { 0.0,      -1.0,      0.0}},
    GP{{-0.75, -0.75,  1.0}, {0.0, 0.875}, {-0.707107, -0.707107, 0.0}}, GP{{-0.75, -0.75, 0.0}, {0.5, 0.875}, {-0.707107, -0.707107, 0.0}}, GP{{-0.75, -0.75, -1.0}, {1.0, 0.875}, {-0.707107, -0.707107, 0.0}},
    GP{{-1.0,   0.0,   1.0}, {0.0, 1.0  }, {-1.0,       0.0,      0.0}}, GP{{-1.0,   0.0,  0.0}, {0.5, 1.0  }, {-1.0,       0.0,      0.0}}, GP{{-1.0,   0.0,  -1.0}, {1.0, 1.0  }, {-1.0,       0.0,      0.0}}}},
  }));
  // clang-format on

  CAPTURE(r, c, sd, controlPoints);
  CHECK_THAT(
    makePatchGrid(BezierPatch{r, c, controlPoints, "material"}, sd).points,
    RangeEquals(expectedPoints | std::views::transform([](const auto& p) {
                  return vm::approx{p};
                })));
}

TEST_CASE("PatchNode")
{
  SECTION("pick")
  {
    using P = BezierPatch::Point;

    // clang-format off
    auto patchNode = PatchNode{BezierPatch{5, 5, {
      P{0.0, 4.0, 0.0}, P{1.0, 4.0, 0.0}, P{2.0, 4.0, 0.0}, P{3.0, 4.0, 0.0}, P{4.0, 4.0, 0.0},
      P{0.0, 3.0, 0.0}, P{1.0, 3.0, 0.0}, P{2.0, 3.0, 0.0}, P{3.0, 3.0, 0.0}, P{4.0, 3.0, 0.0},
      P{0.0, 2.0, 0.0}, P{1.0, 2.0, 0.0}, P{2.0, 2.0, 0.0}, P{3.0, 2.0, 0.0}, P{4.0, 2.0, 0.0},
      P{0.0, 1.0, 0.0}, P{1.0, 1.0, 0.0}, P{2.0, 1.0, 0.0}, P{3.0, 1.0, 0.0}, P{4.0, 1.0, 0.0},
      P{0.0, 0.0, 0.0}, P{1.0, 0.0, 0.0}, P{2.0, 0.0, 0.0}, P{3.0, 0.0, 0.0}, P{4.0, 0.0, 0.0},
    }, "material"}};
    // clang-format on

    using T = std::tuple<vm::ray3d, std::optional<vm::vec3d>>;

    // clang-format off
    const auto
    [pickRay,                                        expectedHitPoint  ] = GENERATE(values<T>({
    {vm::ray3d{vm::vec3d{2, 2,  1}, vm::vec3d{0, 0, -1}}, vm::vec3d{2, 2, 0}},
    {vm::ray3d{vm::vec3d{2, 2, -1}, vm::vec3d{0, 0, 1}}, vm::vec3d{2, 2, 0}},
    {vm::ray3d{vm::vec3d{2, 3,  1}, vm::vec3d{0, 0, -1}}, vm::vec3d{2, 3, 0}},
    {vm::ray3d{vm::vec3d{2, 3,  1}, vm::vec3d{0, 0, 1}}, std::nullopt     },
    {vm::ray3d{vm::vec3d{0, -1, 1}, vm::vec3d{0, 0, -1}}, std::nullopt     },
    }));
    // clang-format on

    CAPTURE(pickRay);

    const auto editorContext = EditorContext{};
    auto pickResult = PickResult{};
    patchNode.pick(editorContext, pickRay, pickResult);

    if (expectedHitPoint.has_value())
    {
      CHECK(pickResult.size() == 1u);

      const auto hit = pickResult.all().front();
      CHECK(hit.hitPoint() == expectedHitPoint);
    }
    else
    {
      CHECK(pickResult.size() == 0u);
    }
  }

  SECTION("pick returns closest hit on self-overlapping curved patch")
  {
    using P = BezierPatch::Point;

    // U-shaped patch whose earlier row (row 0..2) sits at z = 0 (farther) and later row
    // (row 2..4) folds back to z = 10 (closer) when picked from z = 20 looking -Z.
    // clang-format off
    auto patchNode = PatchNode{BezierPatch{5, 3, {
      P{0.0, 0.0,  0.0}, P{5.0, 0.0,  0.0}, P{10.0, 0.0,  0.0},
      P{0.0, 5.0,  0.0}, P{5.0, 5.0,  0.0}, P{10.0, 5.0,  0.0},
      P{0.0, 10.0, 5.0}, P{5.0, 10.0, 5.0}, P{10.0, 10.0, 5.0},
      P{0.0, 5.0, 10.0}, P{5.0, 5.0, 10.0}, P{10.0, 5.0, 10.0},
      P{0.0, 0.0, 10.0}, P{5.0, 0.0, 10.0}, P{10.0, 0.0, 10.0},
    }, "material"}};
    // clang-format on

    const auto editorContext = EditorContext{};
    auto pickResult = PickResult{};
    const auto pickRay = vm::ray3d{vm::vec3d{5.0, 2.0, 20.0}, vm::vec3d{0.0, 0.0, -1.0}};
    patchNode.pick(editorContext, pickRay, pickResult);

    REQUIRE(pickResult.size() == 1u);
    const auto hit = pickResult.all().front();
    CHECK(hit.hitPoint().z() > 7.5);
    CHECK(hit.distance() < 12.5);
  }

  SECTION("projectedArea")
  {
    using P = BezierPatch::Point;

    // clang-format off
    auto patchNode = PatchNode{BezierPatch{3, 3, {
      P{0.0, 0.0,  0.0, 0.0, 0.0}, P{2.0, 0.0,  0.0, 0.5, 0.0}, P{4.0, 0.0,  0.0, 1.0, 0.0},
      P{0.0, 4.0,  8.0, 0.0, 0.5}, P{2.0, 4.0,  8.0, 0.5, 0.5}, P{4.0, 4.0,  8.0, 1.0, 0.5},
      P{0.0, 8.0, 16.0, 0.0, 1.0}, P{2.0, 8.0, 16.0, 0.5, 1.0}, P{4.0, 8.0, 16.0, 1.0, 1.0},
    }, "material"}};
    // clang-format on

    // physical bounds size is {4.0, 8.0, 16.0}
    CHECK(patchNode.projectedArea(vm::axis::x) == 128.0);
    CHECK(patchNode.projectedArea(vm::axis::y) == 64.0);
    CHECK(patchNode.projectedArea(vm::axis::z) == 32.0);
    CHECK(patchNode.projectedArea(static_cast<vm::axis::type>(3)) == 0.0);
  }
}

namespace
{

// installs a provider for its lifetime
struct ProviderGuard
{
  explicit ProviderGuard(AutomaticPatchGridProvider provider)
  {
    setAutomaticPatchGridProvider(std::move(provider));
  }
  ~ProviderGuard() { setAutomaticPatchGridProvider({}); }
  ProviderGuard(const ProviderGuard&) = delete;
  ProviderGuard& operator=(const ProviderGuard&) = delete;
};

/**
 * 5 rows × 3 columns: two surfaces along the rows, one along the columns, so rows and
 * columns are not interchangeable; every control point distinct and the surface curved.
 */
BezierPatch nonSquarePatch(std::optional<PatchSubdivisions> subdivisions = std::nullopt)
{
  auto points = std::vector<BezierPatch::Point>{};
  for (size_t r = 0u; r < 5u; ++r)
  {
    for (size_t c = 0u; c < 3u; ++c)
    {
      points.push_back(BezierPatch::Point{
        32.0 * double(c),
        48.0 * double(r),
        (r % 2u == 1u ? 16.0 : 0.0) + (c == 1u ? 8.0 : 0.0),
        // UVs not a multiple of the positions
        0.3 * double(c * c),
        0.1 + 0.05 * double(r * r) + 0.02 * double(c)});
    }
  }
  return BezierPatch{5, 3, std::move(points), "material", subdivisions};
}

bool sameGridPoints(const PatchGrid& lhs, const PatchGrid& rhs, const double epsilon)
{
  if (
    lhs.pointRowCount != rhs.pointRowCount
    || lhs.pointColumnCount != rhs.pointColumnCount
    || lhs.points.size() != rhs.points.size())
  {
    return false;
  }
  for (size_t i = 0u; i < lhs.points.size(); ++i)
  {
    if (
      !vm::is_equal(lhs.points[i].position, rhs.points[i].position, epsilon)
      || !vm::is_equal(lhs.points[i].uvCoords, rhs.points[i].uvCoords, epsilon)
      || !vm::is_equal(lhs.points[i].normal, rhs.points[i].normal, epsilon))
    {
      return false;
    }
  }
  return true;
}

} // namespace

TEST_CASE("makePatchGrid at parameters")
{
  const auto patch = nonSquarePatch();

  SECTION("today's even 8 a surface, as parameters, gives today's grid")
  {
    const auto even = makePatchGrid(patch, 3u);
    CHECK(even.pointRowCount == 17u);
    CHECK(even.pointColumnCount == 9u);
    REQUIRE(even.rowParams.size() == 17u);
    REQUIRE(even.columnParams.size() == 9u);
    CHECK(even.rowParams.front() == 0.0);
    CHECK(even.rowParams[8] == 0.5);
    CHECK(even.rowParams.back() == 1.0);
    CHECK(even.columnParams[4] == 0.5);

    const auto params = evenPatchGridParams(patch, 8u, 8u);
    CHECK(params.rowParams == even.rowParams);
    CHECK(params.columnParams == even.columnParams);

    const auto atParams = makePatchGrid(patch, params.rowParams, params.columnParams);
    CHECK(sameGridPoints(atParams, even, 1e-9));
    CHECK(atParams.rowParams == even.rowParams);
    CHECK(atParams.columnParams == even.columnParams);
  }

  SECTION("uneven parameters: each point is the surface at its parameter pair")
  {
    const auto rowParams = std::vector<double>{0.0, 0.1, 0.5, 0.55, 1.0};
    const auto columnParams = std::vector<double>{0.0, 0.3, 1.0};
    const auto grid = makePatchGrid(patch, rowParams, columnParams);
    REQUIRE(grid.pointRowCount == 5u);
    REQUIRE(grid.pointColumnCount == 3u);
    for (size_t r = 0u; r < 5u; ++r)
    {
      for (size_t c = 0u; c < 3u; ++c)
      {
        const auto expected = patch.evaluateAt(columnParams[c], rowParams[r]);
        CHECK(vm::is_equal(grid.point(r, c).position, expected.xyz(), 1e-9));
        CHECK(vm::is_equal(
          grid.point(r, c).uvCoords, vm::vec2d{expected[3], expected[4]}, 1e-9));
      }
    }
  }
}

TEST_CASE("PatchNode display grid at the game's cut")
{
  SECTION("explicit subdivisions: h steps a surface across the rows, v across the columns")
  {
    using T = std::tuple<size_t, size_t>;
    const auto [h, v] = GENERATE(values<T>({{1, 1}, {2, 3}, {8, 8}}));
    CAPTURE(h, v);

    const auto patch = nonSquarePatch(PatchSubdivisions{h, v});
    const auto node = PatchNode{patch};
    const auto& grid = node.grid();

    // 2 surfaces along the rows, 1 along the columns
    CHECK(grid.pointRowCount == 2u * h + 1u);
    CHECK(grid.pointColumnCount == v + 1u);
    REQUIRE(grid.rowParams.size() == grid.pointRowCount);
    REQUIRE(grid.columnParams.size() == grid.pointColumnCount);
    CHECK(grid.rowParams[h] == 0.5);

    // the corners and the row on the surfaces' boundary are the control points
    CHECK(vm::is_equal(grid.point(0, 0).position, patch.controlPoint(0, 0).xyz(), 1e-9));
    CHECK(vm::is_equal(grid.point(0, v).position, patch.controlPoint(0, 2).xyz(), 1e-9));
    CHECK(vm::is_equal(grid.point(h, 0).position, patch.controlPoint(2, 0).xyz(), 1e-9));
    CHECK(vm::is_equal(grid.point(h, v).position, patch.controlPoint(2, 2).xyz(), 1e-9));
    CHECK(vm::is_equal(
      grid.point(2u * h, v).position, patch.controlPoint(4, 2).xyz(), 1e-9));

    // sampled at k / h and l / v within each surface
    for (size_t r = 0u; r < grid.pointRowCount; ++r)
    {
      for (size_t c = 0u; c < grid.pointColumnCount; ++c)
      {
        const auto expected = patch.evaluateAt(
          double(c) / double(v), double(r) / double(2u * h));
        CHECK(vm::is_equal(grid.point(r, c).position, expected.xyz(), 1e-9));
        CHECK(vm::is_equal(
          grid.point(r, c).uvCoords, vm::vec2d{expected[3], expected[4]}, 1e-9));
      }
    }
  }

  SECTION("an automatic patch without a provider gets 8 a surface")
  {
    REQUIRE(!automaticPatchGridProvider());
    const auto node = PatchNode{nonSquarePatch()};
    CHECK(node.grid() == makePatchGrid(nonSquarePatch(), 3u));
  }

  SECTION("beyond 65,535 points the default grid")
  {
    // 9 × 9 control points (4 × 4 surfaces) at 64 × 64: 257 × 257 = 66,049 points
    auto points = std::vector<BezierPatch::Point>{};
    for (size_t r = 0u; r < 9u; ++r)
    {
      for (size_t c = 0u; c < 9u; ++c)
      {
        points.push_back(BezierPatch::Point{
          16.0 * double(c), 16.0 * double(r), double((r * c) % 3u), 0.0, 0.0});
      }
    }
    auto patch = BezierPatch{9, 9, points, "material", PatchSubdivisions{64, 64}};
    CHECK(PatchNode{patch}.grid().pointRowCount == 33u);

    // 63 × 63: 253 × 253 = 64,009, the game's cut
    patch.setExplicitSubdivisions(PatchSubdivisions{63, 63});
    CHECK(PatchNode{patch}.grid().pointRowCount == 253u);
  }

  SECTION("the provider's parameters for an automatic patch, not for an explicit one")
  {
    auto calls = 0;
    const auto guard = ProviderGuard{[&](const BezierPatch&) {
      ++calls;
      return std::optional{PatchGridParams{{0.0, 0.25, 1.0}, {0.0, 1.0}}};
    }};

    const auto automatic = PatchNode{nonSquarePatch()};
    CHECK(calls == 1);
    CHECK(automatic.grid().pointRowCount == 3u);
    CHECK(automatic.grid().pointColumnCount == 2u);
    CHECK(automatic.grid().rowParams == std::vector<double>{0.0, 0.25, 1.0});
    CHECK(vm::is_equal(
      automatic.grid().point(1, 0).position,
      nonSquarePatch().evaluateAt(0.0, 0.25).xyz(),
      1e-9));

    const auto explicitNode = PatchNode{nonSquarePatch(PatchSubdivisions{2, 3})};
    CHECK(calls == 1);
    CHECK(explicitNode.grid().pointRowCount == 5u);
    CHECK(explicitNode.grid().pointColumnCount == 4u);
  }

  SECTION("a refused or unusable provider answer falls back to 8 a surface")
  {
    const auto answer = GENERATE(
      std::optional<PatchGridParams>{},
      std::optional{PatchGridParams{{0.0, 0.5}, {0.0, 1.0}}},
      std::optional{PatchGridParams{{0.0, 0.7, 0.5, 1.0}, {0.0, 1.0}}},
      std::optional{PatchGridParams{{0.0}, {0.0, 1.0}}});
    const auto guard =
      ProviderGuard{[&](const BezierPatch&) { return answer; }};

    CHECK(PatchNode{nonSquarePatch()}.grid() == makePatchGrid(nonSquarePatch(), 3u));
  }

  SECTION("counts whose grid size would wrap fall back without allocating")
  {
    // a map file may carry any positive counts: 3 × 1431655765 + 1 = 2^32 on a 7 × 7
    // patch, whose product wraps a 64-bit size to 0
    auto points = std::vector<BezierPatch::Point>{};
    for (size_t r = 0u; r < 7u; ++r)
    {
      for (size_t c = 0u; c < 7u; ++c)
      {
        points.push_back(BezierPatch::Point{16.0 * double(c), 16.0 * double(r), 0.0, 0, 0});
      }
    }
    const auto wrapping =
      BezierPatch{7, 7, points, "material", PatchSubdivisions{1431655765u, 1431655765u}};
    CHECK(PatchNode{wrapping}.grid() == makePatchGrid(wrapping, 3u));

    const auto huge = nonSquarePatch(PatchSubdivisions{
      std::numeric_limits<size_t>::max(), std::numeric_limits<size_t>::max() - 1u});
    CHECK(PatchNode{huge}.grid() == makePatchGrid(huge, 3u));

    const auto oneHuge =
      nonSquarePatch(PatchSubdivisions{1u, std::numeric_limits<size_t>::max() / 2u});
    CHECK(PatchNode{oneHuge}.grid() == makePatchGrid(oneHuge, 3u));
  }

  SECTION("a provider answer beyond the point bound falls back")
  {
    // 300 × 300 = 90,000 points, each list valid
    auto params = std::vector<double>{};
    for (size_t i = 0u; i < 300u; ++i)
    {
      params.push_back(i + 1u == 300u ? 1.0 : double(i) / 299.0);
    }
    const auto guard = ProviderGuard{
      [&](const BezierPatch&) { return std::optional{PatchGridParams{params, params}}; }};
    CHECK(PatchNode{nonSquarePatch()}.grid() == makePatchGrid(nonSquarePatch(), 3u));
  }

  SECTION("a NaN in a provider answer falls back")
  {
    const auto guard = ProviderGuard{[](const BezierPatch&) {
      return std::optional{PatchGridParams{
        {0.0, std::numeric_limits<double>::quiet_NaN(), -1.0, 1.0}, {0.0, 1.0}}};
    }};
    CHECK(PatchNode{nonSquarePatch()}.grid() == makePatchGrid(nonSquarePatch(), 3u));
  }

  SECTION("a parameter of 2^-30 keeps its place")
  {
    const auto tiny = std::ldexp(1.0, -30);
    const auto guard = ProviderGuard{[&](const BezierPatch&) {
      return std::optional{PatchGridParams{{0.0, tiny, 1.0}, {0.0, 1.0}}};
    }};
    const auto node = PatchNode{nonSquarePatch()};
    REQUIRE(node.grid().pointRowCount == 3u);
    CHECK(node.grid().rowParams[1] == tiny);
    const auto expected = nonSquarePatch().evaluateAt(0.0, tiny);
    CHECK(vm::is_equal(node.grid().point(1, 0).position, expected.xyz(), 1e-12));
    // not snapped onto the first row
    CHECK(node.grid().point(1, 0).position.y() > 0.0);
  }

  SECTION("a clone copies the grid instead of making it again")
  {
    const auto original = PatchNode{nonSquarePatch()};
    REQUIRE(original.grid() == makePatchGrid(nonSquarePatch(), 3u));

    auto calls = 0;
    const auto guard = ProviderGuard{[&](const BezierPatch&) {
      ++calls;
      return std::optional{PatchGridParams{{0.0, 1.0}, {0.0, 1.0}}};
    }};
    const auto clone =
      std::unique_ptr<PatchNode>{static_cast<PatchNode*>(original.clone(vm::bbox3d{8192.0}))};
    CHECK(calls == 0);
    CHECK(clone->grid() == original.grid());
    // a new node with the provider installed would get the provider's grid
    CHECK(PatchNode{nonSquarePatch()}.grid().pointRowCount == 2u);
  }

  SECTION("the provider slot may be swapped while it is read")
  {
    const auto provider = [](const BezierPatch&) {
      return std::optional{PatchGridParams{{0.0, 1.0}, {0.0, 1.0}}};
    };
    auto stop = std::atomic<bool>{false};
    auto writer = std::thread{[&]() {
      for (auto i = 0; i < 2000; ++i)
      {
        setAutomaticPatchGridProvider(i % 2 == 0 ? AutomaticPatchGridProvider{provider}
                                                 : AutomaticPatchGridProvider{});
      }
      stop = true;
    }};
    auto built = 0;
    while (!stop)
    {
      const auto rows = PatchNode{nonSquarePatch()}.grid().pointRowCount;
      CHECK((rows == 2u || rows == 17u));
      ++built;
    }
    writer.join();
    setAutomaticPatchGridProvider({});
    CHECK(built > 0);
  }

  SECTION("setPatch rebuilds the grid")
  {
    auto node = PatchNode{nonSquarePatch()};
    REQUIRE(node.grid().pointRowCount == 17u);

    auto previous = node.setPatch(nonSquarePatch(PatchSubdivisions{1, 1}));
    CHECK(node.grid().pointRowCount == 3u);
    CHECK(node.grid().pointColumnCount == 2u);

    // what undo does: the previous patch swapped back
    static_cast<void>(node.setPatch(std::move(previous)));
    CHECK(node.grid() == makePatchGrid(nonSquarePatch(), 3u));
  }
}

} // namespace tb::mdl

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
#include "mdl/Map_Patches.h"
#include "mdl/PatchNode.h"
#include "ui/PatchCollision.h"
#include "ui/PatchCollisionCache.h"

#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

using Segment = std::pair<vm::vec3f, vm::vec3f>;

// the edges as segments with their two ends in a fixed order, sorted
std::vector<Segment> segmentsOf(const std::vector<vm::vec3f>& edges)
{
  auto segments = std::vector<Segment>{};
  for (auto i = std::size_t{0}; i + 1 < edges.size(); i += 2)
  {
    auto a = edges[i];
    auto b = edges[i + 1];
    if (b < a)
    {
      std::swap(a, b);
    }
    segments.emplace_back(a, b);
  }
  std::ranges::sort(segments);
  return segments;
}

Segment segment(const vm::vec3f& a, const vm::vec3f& b)
{
  return b < a ? Segment{b, a} : Segment{a, b};
}

/**
 * 5 rows × 3 columns, rows and columns not interchangeable: row r at y = 32 r, column c
 * at x = 32 c, and row 2 raised to z = 16 (rows 1 and 3 half way), so that each 3 × 3
 * surface is a ruled sheet along x. With 1 × 1 explicit subdivisions the collision grid
 * is the surface corners: rows 0, 2, 4 along the engine's width, columns 0, 2 along its
 * height; two planar cells, two quads.
 */
mdl::BezierPatch asymmetricPatch()
{
  auto points = std::vector<mdl::BezierPatch::Point>{};
  for (auto r = 0; r < 5; ++r)
  {
    const auto z = r == 2 ? 16.0 : (r == 1 || r == 3) ? 8.0 : 0.0;
    for (auto c = 0; c < 3; ++c)
    {
      points.push_back(mdl::BezierPatch::Point{32.0 * c, 32.0 * r, z, 0.0, 0.0});
    }
  }
  return mdl::BezierPatch{5, 3, std::move(points), "material", mdl::PatchSubdivisions{1, 1}};
}

// a quarter arch: straight across its rows (y = 64 r), bent across its columns
mdl::BezierPatch archPatch()
{
  // clang-format off
  return mdl::BezierPatch{3, 3, {
    {0, 0, 0},   {0, 0, 64},   {64, 0, 64},
    {0, 64, 0},  {0, 64, 64},  {64, 64, 64},
    {0, 128, 0}, {0, 128, 64}, {64, 128, 64} }, "material"};
  // clang-format on
}

} // namespace

TEST_CASE("PatchCollision")
{
  SECTION("patchCollisionAvailable follows the build")
  {
#ifdef TB_ENABLE_LIT_PREVIEW
    CHECK(patchCollisionAvailable());
#else
    CHECK_FALSE(patchCollisionAvailable());
#endif
  }

#ifdef TB_ENABLE_LIT_PREVIEW
  SECTION("the edges of an asymmetric 5 x 3 patch sit where its control grid puts them")
  {
    const auto edges = patchCollisionEdges(asymmetricPatch());
    REQUIRE(edges.size() % 2 == 0);

    // the corners of the two quads: (row, column) -> (32 c, 32 r, z(r))
    const auto p = [](const int r, const int c) {
      return vm::vec3f{32.0f * float(c), 32.0f * float(r), r == 2 ? 16.0f : 0.0f};
    };
    auto expected = std::vector<Segment>{
      // along the rows (the engine's width), in both columns
      segment(p(0, 0), p(2, 0)),
      segment(p(2, 0), p(4, 0)),
      segment(p(0, 2), p(2, 2)),
      segment(p(2, 2), p(4, 2)),
      // across the columns, in each of the three rows; row 2's is shared, once
      segment(p(0, 0), p(0, 2)),
      segment(p(2, 0), p(2, 2)),
      segment(p(4, 0), p(4, 2)),
    };
    std::ranges::sort(expected);
    CHECK(segmentsOf(edges) == expected);

    // the middle of the shared edge is on the raised row, half way across the columns
    const auto shared = segment(p(2, 0), p(2, 2));
    CHECK((shared.first + shared.second) / 2.0f == vm::vec3f{32, 64, 16});
  }

  SECTION("each shared edge once: a 5 x 2 grid of quads has 13 edges")
  {
    // curved within the plane z = 0 along the rows, explicit 4 x 1: 5 x 2 vertices
    // clang-format off
    const auto patch = mdl::BezierPatch{3, 3, {
      {0, 0, 0},  {0, 32, 0},  {0, 64, 0},
      {32, 16, 0}, {32, 48, 0}, {32, 80, 0},
      {64, 0, 0}, {64, 32, 0}, {64, 64, 0} }, "material", mdl::PatchSubdivisions{4, 1}};
    // clang-format on
    const auto edges = patchCollisionEdges(patch);
    // 4 cells: 4 × 2 edges along the rows, 5 across; 16 polygon edges, 3 shared
    CHECK(edges.size() == 13u * 2u);
    const auto segments = segmentsOf(edges);
    CHECK(std::ranges::adjacent_find(segments) == segments.end());
  }

  SECTION("a patch the engine code refuses has no edges")
  {
    auto patch = archPatch();
    patch.setExplicitSubdivisions(mdl::PatchSubdivisions{65, 1});
    CHECK(patchCollisionEdges(patch).empty());
  }
#else
  SECTION("without the lit preview there are no edges")
  {
    CHECK(patchCollisionEdges(asymmetricPatch()).empty());
  }
#endif

  SECTION("automaticPatchSubdivisions")
  {
#ifdef TB_ENABLE_LIT_PREVIEW
    // the engine code: 1 along the arch's straight direction, more along the bent one
    const auto arch = automaticPatchSubdivisions(archPatch());
    CHECK(arch.horizontal == 1u);
    CHECK(arch.vertical >= 2u);

    // refused by the engine code (its adaptive subdivision would never end at z = 1e8):
    // the model's own base, 1 along the straight direction
    auto points = std::vector<mdl::BezierPatch::Point>{};
    for (auto r = 0; r < 3; ++r)
    {
      for (auto c = 0; c < 3; ++c)
      {
        points.push_back(
          mdl::BezierPatch::Point{16.0 * r, 16.0 * c, 1.0e8 + (r == 1 ? 16.0 : 0.0), 0, 0});
      }
    }
    const auto endless = mdl::BezierPatch{3, 3, std::move(points), "material"};
    // the engine code would give 1 along the straight direction and a span count along
    // the other; the model's base gives the default there
    CHECK(
      automaticPatchSubdivisions(endless)
      == mdl::PatchSubdivisions{mdl::DefaultPatchSubdivisions.horizontal, 1});
    CHECK(
      automaticPatchSubdivisions(endless) == mdl::defaultAutomaticPatchSubdivisions(endless));
#else
    // the model's own base
    CHECK(
      automaticPatchSubdivisions(archPatch())
      == mdl::PatchSubdivisions{1, mdl::DefaultPatchSubdivisions.vertical});
#endif
  }
}

TEST_CASE("Game patch grid provider")
{
  // a test's scope guard, as the model's header asks for
  struct Uninstall
  {
    ~Uninstall() { uninstallGamePatchGridProvider(); }
  } uninstall;

  installGamePatchGridProvider();
  const auto arch = mdl::PatchNode{archPatch()};
  const auto& grid = arch.grid();

#ifdef TB_ENABLE_LIT_PREVIEW
  REQUIRE(mdl::automaticPatchGridProvider());
  const auto params = gamePatchGridParams(archPatch());
  REQUIRE(params);
  // straight across the rows: the game removes every inner row; bent across the columns
  CHECK(params->rowParams == std::vector<double>{0.0, 1.0});
  CHECK(params->columnParams.size() > 2u);

  CHECK(grid.pointRowCount == params->rowParams.size());
  CHECK(grid.pointColumnCount == params->columnParams.size());
  CHECK(grid.rowParams == params->rowParams);
  CHECK(grid.columnParams == params->columnParams);

  // an explicit patch keeps its own counts
  auto explicitArch = archPatch();
  explicitArch.setExplicitSubdivisions(mdl::PatchSubdivisions{3, 5});
  const auto explicitNode = mdl::PatchNode{explicitArch};
  CHECK(explicitNode.grid().pointRowCount == 4u);
  CHECK(explicitNode.grid().pointColumnCount == 6u);

  uninstallGamePatchGridProvider();
  CHECK_FALSE(mdl::automaticPatchGridProvider());
  CHECK(mdl::PatchNode{archPatch()}.grid().pointRowCount == 9u);
#else
  CHECK_FALSE(mdl::automaticPatchGridProvider());
  CHECK_FALSE(gamePatchGridParams(archPatch()));
  CHECK(grid.pointRowCount == 9u);
#endif
}

// hidden: the provider's cost a patch, for the loading cost of maps with many patches
TEST_CASE("Game patch grid provider timing", "[.timing]")
{
  const auto patchOf = [](const size_t side) {
    auto points = std::vector<mdl::BezierPatch::Point>{};
    for (size_t r = 0u; r < side; ++r)
    {
      for (size_t c = 0u; c < side; ++c)
      {
        // curved both ways
        points.push_back(mdl::BezierPatch::Point{
          32.0 * double(c),
          32.0 * double(r),
          (r % 2u == 1u ? 24.0 : 0.0) + (c % 2u == 1u ? 24.0 : 0.0),
          0.0,
          0.0});
      }
    }
    return mdl::BezierPatch{side, side, std::move(points), "material"};
  };

  for (const auto side : {size_t{3}, size_t{9}})
  {
    const auto patch = patchOf(side);
    constexpr auto Repeats = 2000;

    auto start = std::chrono::steady_clock::now();
    auto cells = size_t{0};
    for (auto i = 0; i < Repeats; ++i)
    {
      const auto params = gamePatchGridParams(patch);
      cells += params ? params->rowParams.size() * params->columnParams.size() : 0u;
    }
    const auto providerMicros =
      std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start)
        .count()
      / Repeats;

    start = std::chrono::steady_clock::now();
    for (auto i = 0; i < Repeats; ++i)
    {
      cells += mdl::makePatchGrid(patch, 3u).points.size();
    }
    const auto defaultGridMicros =
      std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start)
        .count()
      / Repeats;

    const auto params = gamePatchGridParams(patch);
    WARN(
      side << " x " << side << ": provider " << providerMicros
           << " us a patch (grid "
           << (params ? params->rowParams.size() : 0u) << " x "
           << (params ? params->columnParams.size() : 0u)
           << "); today's 8-a-surface grid " << defaultGridMicros << " us; " << cells);
  }
}

TEST_CASE("PatchCollisionCache")
{
  auto node = mdl::PatchNode{asymmetricPatch()};
  auto other = mdl::PatchNode{archPatch()};
  auto cache = PatchCollisionCache{};

  CHECK(cache.findEdges(node) == nullptr);
  CHECK(cache.findStaleEdges(node) == nullptr);

  const auto& edges = cache.edges(node);
  CHECK(edges == patchCollisionEdges(node.patch()));
  CHECK(cache.findEdges(node) == &edges);
  CHECK(&cache.edges(node) == &edges);
  const auto oldEdges = edges;

  SECTION("a changed patch misses, its stale edges stay until computed anew")
  {
    // a corner of the raised row moved up
    auto changed = node.patch();
    changed.setControlPoint(2, 0, mdl::BezierPatch::Point{0, 64, 32, 0, 0});
    static_cast<void>(node.setPatch(std::move(changed)));

    CHECK(cache.findEdges(node) == nullptr);
    const auto* stale = cache.findStaleEdges(node);
    REQUIRE(stale != nullptr);
    CHECK(*stale == oldEdges);

    const auto& fresh = cache.edges(node);
    CHECK(fresh == patchCollisionEdges(node.patch()));
    CHECK(cache.findEdges(node) == &fresh);
#ifdef TB_ENABLE_LIT_PREVIEW
    CHECK(fresh != oldEdges);
#endif
  }

  SECTION("keepOnly drops the unselected nodes")
  {
    cache.edges(other);
    REQUIRE(cache.findEdges(other) != nullptr);

    cache.keepOnly({&other});
    CHECK(cache.findEdges(node) == nullptr);
    CHECK(cache.findStaleEdges(node) == nullptr);
    CHECK(cache.findEdges(other) != nullptr);

    cache.keepOnly({});
    CHECK(cache.findEdges(other) == nullptr);
  }

  SECTION("clear drops everything")
  {
    cache.edges(other);
    cache.clear();
    CHECK(cache.findEdges(node) == nullptr);
    CHECK(cache.findEdges(other) == nullptr);
    CHECK(cache.findStaleEdges(node) == nullptr);
  }
}

} // namespace tb::ui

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
#include "mdl/MapFormat.h"
#include "mdl/Polyhedron3.h"
#include "mdl/StairShapes.h"

#include "vm/bbox.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <utility>
#include <vector>

namespace tb::mdl
{
namespace
{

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

bool boundsOverlap(const vm::bbox3d& a, const vm::bbox3d& b)
{
  for (size_t i = 0; i < 3; ++i)
  {
    if (a.max[i] <= b.min[i] + 1e-3 || b.max[i] <= a.min[i] + 1e-3)
    {
      return false;
    }
  }
  return true;
}

/**
 * Every brush valid, closed, convex (its points are exactly its vertices), no edge
 * shorter than StairMinFeature, inside the box, its top at its step's top, and (unless
 * allowed) no two brushes overlapping. Returns the brushes.
 */
std::vector<Brush> checkStairs(
  const StairShapeResult& res,
  const vm::bbox3d& box,
  const double stepHeight,
  const bool allowOverlap)
{
  const vm::bbox3d worldBounds{16384.0};
  const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};

  CHECK(res.stepCount == stairStepCount(box, stepHeight));
  REQUIRE(res.brushes.size() == res.stepOfBrush.size());
  if (res.brushes.empty())
  {
    // only possible if every piece was degenerate and left out
    CHECK(res.dropped > 0u);
    return {};
  }

  auto built = std::vector<Brush>{};
  auto polys = std::vector<Polyhedron3>{};
  auto steps = std::set<size_t>{};
  for (size_t b = 0; b < res.brushes.size(); ++b)
  {
    const auto& pts = res.brushes[b];
    auto brushRes = builder.createBrush(pts, "stone");
    REQUIRE(brushRes.is_success());
    auto brush = std::move(brushRes).value();
    CHECK(brush.closed());
    CHECK(brush.faceCount() >= 5u);
    CHECK(brush.vertexCount() == pts.size());
    for (const auto* edge : brush.edges())
    {
      CHECK(vm::length(edge->vector()) >= StairMinFeature - 1e-6);
    }
    for (const auto& v : brush.vertexPositions())
    {
      for (size_t i = 0; i < 3; ++i)
      {
        CHECK(v[i] >= box.min[i] - 1e-6);
        CHECK(v[i] <= box.max[i] + 1e-6);
      }
    }
    const auto step = res.stepOfBrush[b];
    REQUIRE(step < res.stepCount);
    CHECK(std::abs(brush.bounds().max.z() - stairStepTop(box, stepHeight, step)) < 1e-6);
    steps.insert(step);
    polys.emplace_back(brush.vertexPositions());
    built.push_back(std::move(brush));
  }

  // every step is there unless a degenerate piece was left out, and the rise per step
  // is the step height
  if (res.dropped == 0u)
  {
    CHECK(steps.size() == res.stepCount);
  }
  for (size_t i = 0; i + 1 < res.stepCount; ++i)
  {
    CHECK(
      std::abs(
        stairStepTop(box, stepHeight, i) - (box.min.z() + stepHeight * double(i + 1)))
      < 1e-9);
  }

  if (!allowOverlap)
  {
    for (size_t i = 0; i < polys.size(); ++i)
    {
      for (size_t j = i + 1; j < polys.size(); ++j)
      {
        if (!boundsOverlap(built[i].bounds(), built[j].bounds()))
        {
          continue;
        }
        const auto inter = polys[i].intersect(polys[j]);
        CHECK(polyhedronVolume(inter) <= 0.05);
      }
    }
  }

  return built;
}

const auto Boxes = std::array{
  vm::bbox3d{{0, 0, 0}, {32, 32, 32}},         // small
  vm::bbox3d{{-512, -256, 0}, {512, 256, 512}}, // large
  vm::bbox3d{{0, 0, 0}, {256, 128, 8}},        // flat
  vm::bbox3d{{0, 0, -512}, {64, 32, 512}},     // tall
  vm::bbox3d{{16, -48, 8}, {208, 80, 136}},    // non-square, off the origin
  vm::bbox3d{{0, 0, 0}, {64, 64, 33}},         // last step 1 unit high
};

const auto Directions = std::array{
  StairPlanDirection::PosX,
  StairPlanDirection::NegX,
  StairPlanDirection::PosY,
  StairPlanDirection::NegY,
};

size_t axisOf(const StairPlanDirection direction)
{
  return direction == StairPlanDirection::PosY || direction == StairPlanDirection::NegY
           ? 1u
           : 0u;
}

/** The footprints of the brushes, each as a sorted list of rounded plan points. */
std::multiset<std::vector<std::pair<long, long>>> footprints(
  const StairShapeResult& res, const bool mirror, const size_t axis, const double center)
{
  auto result = std::multiset<std::vector<std::pair<long, long>>>{};
  for (const auto& pts : res.brushes)
  {
    auto plan = std::set<std::pair<long, long>>{};
    for (auto p : pts)
    {
      if (mirror)
      {
        p[axis] = 2.0 * center - p[axis];
      }
      plan.emplace(std::lround(p.x() * 1000.0), std::lround(p.y() * 1000.0));
    }
    result.emplace(plan.begin(), plan.end());
  }
  return result;
}

bool planPointInside(const StairShapeResult& res, const vm::vec2d& p)
{
  for (const auto& pts : res.brushes)
  {
    // the bottom half of the points is the footprint, counter-clockwise
    const auto n = pts.size() / 2;
    auto inside = true;
    for (size_t i = 0; i < n && inside; ++i)
    {
      const auto a = vm::vec2d{pts[i].x(), pts[i].y()};
      const auto b = vm::vec2d{pts[(i + 1) % n].x(), pts[(i + 1) % n].y()};
      const auto e = b - a;
      const auto d = p - a;
      inside = e.x() * d.y() - e.y() * d.x() > 1e-9;
    }
    if (inside)
    {
      return true;
    }
  }
  return false;
}

} // namespace

TEST_CASE("StairShapes.stepCount")
{
  CHECK(stairStepCount(vm::bbox3d{{0, 0, 0}, {64, 64, 128}}, 16.0) == 8u);
  CHECK(stairStepCount(vm::bbox3d{{0, 0, 0}, {64, 64, 130}}, 16.0) == 9u);
  CHECK(stairStepCount(vm::bbox3d{{0, 0, 0}, {64, 64, 8}}, 16.0) == 1u);
  CHECK(stairStepCount(vm::bbox3d{{0, 0, 0}, {64, 64, 8}}, -4.0) == 2u);
  CHECK(stairStepTop(vm::bbox3d{{0, 0, 0}, {64, 64, 33}}, 16.0, 2u) == 33.0);

  const auto tallBox = vm::bbox3d{{0, 0, 0}, {64, 64, 16384}};
  CHECK(stairStepCount(tallBox, 1.0) == 16384u);
  CHECK(stairStepTop(tallBox, 1.0, 0u) == 1.0);
  CHECK(stairStepTop(tallBox, 1.0, 16383u) == 16384.0);
}

double totalBrushesVolume(const std::vector<Brush>& brushes)
{
  auto total = 0.0;
  for (const auto& brush : brushes)
  {
    total += polyhedronVolume(Polyhedron3{brush.vertexPositions()});
  }
  return total;
}

TEST_CASE("StairShapes.squareAllBuildModes")
{
  for (const auto& box : Boxes)
  {
    for (const auto direction : Directions)
    {
      for (const auto stepHeight : {8.0, 16.0, 40.0})
      {
        const auto horizRes = makeSquareStairs(
          box,
          SquareStairParams{stepHeight, direction, StairBuildMode::HorizontalLayers, 8.0});
        const auto vertRes = makeSquareStairs(
          box,
          SquareStairParams{stepHeight, direction, StairBuildMode::VerticalColumns, 8.0});

        const auto axis = axisOf(direction);
        if (box.size()[axis] / double(horizRes.stepCount) < StairMinFeature)
        {
          CHECK(vertRes.brushes.empty());
          continue;
        }

        CHECK(horizRes.dropped == 0u);
        CHECK(vertRes.dropped == 0u);
        const auto horizBrushes = checkStairs(horizRes, box, stepHeight, false);
        const auto vertBrushes = checkStairs(vertRes, box, stepHeight, false);
        CHECK(
          std::abs(totalBrushesVolume(horizBrushes) - totalBrushesVolume(vertBrushes))
          < 1e-2);

        for (const auto thickness : {1.0, 8.0, 64.0})
        {
          const auto floatRes = makeSquareStairs(
            box,
            SquareStairParams{stepHeight, direction, StairBuildMode::Floating, thickness});
          CHECK(floatRes.dropped == 0u);
          CHECK(floatRes.brushes.size() == floatRes.stepCount);
          const auto brushes = checkStairs(floatRes, box, stepHeight, false);
          const auto tread = box.size()[axis] / double(floatRes.stepCount);
          for (size_t b = 0; b < brushes.size(); ++b)
          {
            const auto& bounds = brushes[b].bounds();
            const auto top = stairStepTop(box, stepHeight, floatRes.stepOfBrush[b]);
            CHECK(
              std::abs(bounds.min.z() - std::max(box.min.z(), top - thickness)) < 1e-6);
            CHECK(std::abs(bounds.size()[axis] - tread) < 1e-6);
            CHECK(std::abs(bounds.size()[1u - axis] - box.size()[1u - axis]) < 1e-6);
          }
        }
      }
    }
  }
}

TEST_CASE("StairShapes.floating")
{
  for (const auto& box : Boxes)
  {
    for (const auto direction : Directions)
    {
      for (const auto stepHeight : {8.0, 16.0, 40.0})
      {
        for (const auto thickness : {1.0, 8.0, 64.0})
        {
          const auto res =
            makeFloatingStairs(box, FloatingStairParams{stepHeight, direction, thickness});
          if (box.size()[axisOf(direction)] / double(res.stepCount) < StairMinFeature)
          {
            // treads thinner than the minimum: every step is left out
            CHECK(res.brushes.empty());
            CHECK(res.dropped == res.stepCount);
            continue;
          }
          CHECK(res.dropped == 0u);
          CHECK(res.brushes.size() == res.stepCount);
          const auto brushes = checkStairs(res, box, stepHeight, false);

          const auto axis = axisOf(direction);
          const auto tread = box.size()[axis] / double(res.stepCount);
          for (size_t b = 0; b < brushes.size(); ++b)
          {
            const auto& bounds = brushes[b].bounds();
            const auto top = stairStepTop(box, stepHeight, res.stepOfBrush[b]);
            // a slab Thickness tall, nothing under it, one tread deep
            CHECK(
              std::abs(bounds.min.z() - std::max(box.min.z(), top - thickness)) < 1e-6);
            CHECK(std::abs(bounds.size()[axis] - tread) < 1e-6);
            CHECK(std::abs(bounds.size()[1u - axis] - box.size()[1u - axis]) < 1e-6);
          }
        }
      }
    }
  }
}

TEST_CASE("StairShapes.spiral")
{
  for (const auto& box : Boxes)
  {
    for (const auto shape :
         {SpiralStepShape::BoxWedges,
          SpiralStepShape::CircleWedges,
          SpiralStepShape::RotatedBlocks})
    {
      for (const auto turn : {90.0, 360.0, 720.0, 1000.0})
      {
        for (const auto clockwise : {false, true})
        {
          for (const auto innerRadius : {0.0, 8.0, 5000.0})
          {
            for (const auto direction : {StairPlanDirection::PosX, StairPlanDirection::NegY})
            {
              const auto stepHeight = 16.0;
              const auto res = makeSpiralStairs(
                box,
                SpiralStairParams{
                  stepHeight, direction, turn, clockwise, shape, innerRadius});
              checkStairs(
                res, box, stepHeight, shape == SpiralStepShape::RotatedBlocks);
            }
          }
        }
      }
    }
  }

  SECTION("ordinary settings leave nothing out")
  {
    for (const auto& box :
         {vm::bbox3d{{-64, -64, 0}, {64, 64, 128}},
          vm::bbox3d{{-512, -256, 0}, {512, 256, 512}},
          vm::bbox3d{{0, 0, 0}, {256, 128, 64}}})
    {
      for (const auto shape :
           {SpiralStepShape::BoxWedges,
            SpiralStepShape::CircleWedges,
            SpiralStepShape::RotatedBlocks})
      {
        for (const auto turn : {90.0, 360.0, 720.0})
        {
          for (const auto innerRadius : {0.0, 16.0})
          {
            const auto res = makeSpiralStairs(
              box,
              SpiralStairParams{
                16.0, StairPlanDirection::PosY, turn, true, shape, innerRadius});
            CHECK(res.dropped == 0u);
            checkStairs(res, box, 16.0, shape == SpiralStepShape::RotatedBlocks);
          }
        }
      }
    }
  }

  SECTION("more than one turn: a step reaches down only to the step one turn below")
  {
    const auto box = vm::bbox3d{{-64, -64, 0}, {64, 64, 256}};
    const auto res = makeSpiralStairs(
      box,
      SpiralStairParams{16.0, StairPlanDirection::PosX, 720.0, false, SpiralStepShape::BoxWedges, 0.0});
    REQUIRE(res.stepCount == 16u);
    // 720 degrees over 16 steps: 45 degrees per step, 8 steps per turn
    for (size_t b = 0; b < res.brushes.size(); ++b)
    {
      const auto step = res.stepOfBrush[b];
      auto minZ = res.brushes[b][0].z();
      for (const auto& p : res.brushes[b])
      {
        minZ = std::min(minZ, p.z());
      }
      const auto expected = step < 8u ? 0.0 : stairStepTop(box, 16.0, step - 8u);
      CHECK(std::abs(minZ - expected) < 1e-6);
    }
  }

  SECTION("wedges to the box fill the box corners, wedges on a circle do not")
  {
    const auto box = vm::bbox3d{{-64, -64, 0}, {64, 64, 128}};
    const auto corner = vm::vec2d{63, 60};
    const auto boxRes = makeSpiralStairs(
      box,
      SpiralStairParams{16.0, StairPlanDirection::PosX, 360.0, false, SpiralStepShape::BoxWedges, 0.0});
    const auto circleRes = makeSpiralStairs(
      box,
      SpiralStairParams{16.0, StairPlanDirection::PosX, 360.0, false, SpiralStepShape::CircleWedges, 0.0});
    CHECK(planPointInside(boxRes, corner));
    CHECK_FALSE(planPointInside(circleRes, corner));
    CHECK(planPointInside(circleRes, vm::vec2d{60, 1}));
  }

  SECTION("many thin steps: no slivers")
  {
    const auto box = vm::bbox3d{{-32, -32, 0}, {32, 32, 1024}};
    for (const auto shape :
         {SpiralStepShape::BoxWedges,
          SpiralStepShape::CircleWedges,
          SpiralStepShape::RotatedBlocks})
    {
      for (const auto innerRadius : {0.0, 4.0})
      {
        const auto res = makeSpiralStairs(
          box,
          SpiralStairParams{4.0, StairPlanDirection::PosX, 360.0, false, shape, innerRadius});
        REQUIRE(res.stepCount == 256u);
        checkStairs(res, box, 4.0, shape == SpiralStepShape::RotatedBlocks);
      }
    }
  }

  SECTION("non-integer steps per turn resolves overlap with O(1) lookup")
  {
    const auto box = vm::bbox3d{{-64, -64, 0}, {64, 64, 160}};
    const auto res = makeSpiralStairs(
      box,
      SpiralStairParams{
        16.0, StairPlanDirection::PosX, 500.0, false, SpiralStepShape::BoxWedges, 0.0});
    REQUIRE(res.stepCount == 10u);
    REQUIRE(res.dropped == 0u);
    checkStairs(res, box, 16.0, false);
    for (size_t b = 0; b < res.brushes.size(); ++b)
    {
      const auto step = res.stepOfBrush[b];
      auto minZ = res.brushes[b][0].z();
      for (const auto& p : res.brushes[b])
      {
        minZ = std::min(minZ, p.z());
      }
      const auto expected = step < 7u ? 0.0 : stairStepTop(box, 16.0, step - 7u);
      CHECK(std::abs(minZ - expected) < 1e-6);
    }
  }

  SECTION("tall spiral flights keep exact step count and O(1) overlap heights")
  {
    const auto box = vm::bbox3d{{-64, -64, 0}, {64, 64, 1024}};
    const auto res = makeSpiralStairs(
      box,
      SpiralStairParams{
        1.0, StairPlanDirection::PosX, 720.0, false, SpiralStepShape::BoxWedges, 0.0});
    REQUIRE(res.stepCount == 1024u);
    REQUIRE(res.brushes.size() == 1024u);
    CHECK(res.dropped == 0u);
    // 720 degrees over 1024 steps: 512 steps per turn
    for (size_t b = 0; b < res.brushes.size(); ++b)
    {
      const auto step = res.stepOfBrush[b];
      auto minZ = res.brushes[b][0].z();
      for (const auto& p : res.brushes[b])
      {
        minZ = std::min(minZ, p.z());
      }
      const auto expected = step < 512u ? 0.0 : stairStepTop(box, 1.0, step - 512u);
      CHECK(std::abs(minZ - expected) < 1e-6);
    }
  }

  SECTION("tall spiral circle wedges drop nearly collinear arc corners for Polyhedron3")
  {
    const auto box = vm::bbox3d{{-24, -24, 0}, {24, 24, 15360}};
    const auto res = makeSpiralStairs(
      box,
      SpiralStairParams{
        1024.0,
        StairPlanDirection::PosX,
        360.0,
        false,
        SpiralStepShape::CircleWedges,
        0.0});
    REQUIRE(res.stepCount == 15u);
    CHECK(res.dropped == 0u);
    checkStairs(res, box, 1024.0, false);
  }

  SECTION("rotated blocks drop steps whose reach is under StairMinFeature")
  {
    const auto squareBox = vm::bbox3d{{-64, -64, 0}, {64, 64, 128}};
    for (const auto innerRadius : {63.8, 5000.0})
    {
      CAPTURE(innerRadius);
      const auto res = makeSpiralStairs(
        squareBox,
        SpiralStairParams{
          16.0,
          StairPlanDirection::PosX,
          360.0,
          false,
          SpiralStepShape::RotatedBlocks,
          innerRadius});
      CHECK(res.brushes.empty());
      CHECK(res.dropped == res.stepCount);
    }

    const auto rectBox = vm::bbox3d{{-128, -64, 0}, {128, 64, 128}};
    const auto partial = makeSpiralStairs(
      rectBox,
      SpiralStairParams{
        16.0,
        StairPlanDirection::PosX,
        360.0,
        false,
        SpiralStepShape::RotatedBlocks,
        62.0});
    CHECK(!partial.brushes.empty());
    CHECK(partial.dropped > 0u);
    checkStairs(partial, rectBox, 16.0, true);
  }

  SECTION("zero-size bounds return empty without NaN")
  {
    for (const auto& box :
         {vm::bbox3d{{0, 0, 0}, {64, 0, 64}},
          vm::bbox3d{{0, 0, 0}, {0, 64, 64}},
          vm::bbox3d{{0, 0, 0}, {64, 64, 0}}})
    {
      const auto floatingRes = makeFloatingStairs(box, FloatingStairParams{});
      CHECK(floatingRes.brushes.empty());
      CHECK(floatingRes.dropped == floatingRes.stepCount);

      for (const auto shape :
           {SpiralStepShape::BoxWedges,
            SpiralStepShape::CircleWedges,
            SpiralStepShape::RotatedBlocks})
      {
        const auto spiralRes = makeSpiralStairs(
          box,
          SpiralStairParams{16.0, StairPlanDirection::PosX, 360.0, false, shape, 0.0});
        CHECK(spiralRes.brushes.empty());
        CHECK(spiralRes.dropped == spiralRes.stepCount);
      }

      const auto alienRes = makeAlienStairs(box, AlienStairParams{});
      CHECK(alienRes.brushes.empty());
      CHECK(alienRes.dropped == alienRes.stepCount);
    }
  }

  SECTION("horizontal layers and floating build modes work cleanly on spiral stairs")
  {
    const auto box = vm::bbox3d{{-64, -64, 0}, {64, 64, 128}};
    for (const auto shape :
         {SpiralStepShape::BoxWedges,
          SpiralStepShape::CircleWedges,
          SpiralStepShape::RotatedBlocks})
    {
      for (const auto innerRadius : {0.0, 16.0})
      {
        const auto vertRes = makeSpiralStairs(
          box,
          SpiralStairParams{
            16.0,
            StairPlanDirection::PosX,
            360.0,
            false,
            shape,
            innerRadius,
            StairBuildMode::VerticalColumns,
            8.0});
        const auto horizRes = makeSpiralStairs(
          box,
          SpiralStairParams{
            16.0,
            StairPlanDirection::PosX,
            360.0,
            false,
            shape,
            innerRadius,
            StairBuildMode::HorizontalLayers,
            8.0});
        const auto floatRes = makeSpiralStairs(
          box,
          SpiralStairParams{
            16.0,
            StairPlanDirection::PosX,
            360.0,
            false,
            shape,
            innerRadius,
            StairBuildMode::Floating,
            8.0});

        const auto allowOverlap = shape == SpiralStepShape::RotatedBlocks;
        const auto vertBrushes = checkStairs(vertRes, box, 16.0, allowOverlap);
        const auto horizBrushes = checkStairs(horizRes, box, 16.0, allowOverlap);
        const auto floatBrushes = checkStairs(floatRes, box, 16.0, allowOverlap);

        if (shape == SpiralStepShape::BoxWedges && innerRadius == 0.0)
        {
          CHECK(
            std::abs(totalBrushesVolume(vertBrushes) - totalBrushesVolume(horizBrushes))
            < 1.0);
        }
        if (shape == SpiralStepShape::RotatedBlocks)
        {
          // Solid RotatedBlocks in HorizontalLayers mode must ground solidly (never float)
          for (const auto& b : horizBrushes)
          {
            CHECK(std::abs(b.bounds().min.z() - box.min.z()) < 1e-6);
          }
        }

        for (size_t b = 0; b < floatBrushes.size(); ++b)
        {
          const auto top = stairStepTop(box, 16.0, floatRes.stepOfBrush[b]);
          CHECK(std::abs(floatBrushes[b].bounds().min.z() - std::max(0.0, top - 8.0)) < 1e-6);
        }
      }
    }

    // Multi-turn floating spiral still clamps above lowerTurnTop so turns never intersect
    const auto tallBox = vm::bbox3d{{-64, -64, 0}, {64, 64, 256}};
    const auto multiFloat = makeSpiralStairs(
      tallBox,
      SpiralStairParams{
        16.0,
        StairPlanDirection::PosX,
        720.0,
        false,
        SpiralStepShape::BoxWedges,
        0.0,
        StairBuildMode::Floating,
        200.0});
    CHECK(multiFloat.dropped == 0u);
    checkStairs(multiFloat, tallBox, 16.0, false);

    // Multi-turn horizontal layers spiral has zero overlap and exact volume parity
    const auto multiVert = makeSpiralStairs(
      tallBox,
      SpiralStairParams{
        16.0,
        StairPlanDirection::PosX,
        720.0,
        false,
        SpiralStepShape::BoxWedges,
        0.0,
        StairBuildMode::VerticalColumns,
        8.0});
    const auto multiHoriz = makeSpiralStairs(
      tallBox,
      SpiralStairParams{
        16.0,
        StairPlanDirection::PosX,
        720.0,
        false,
        SpiralStepShape::BoxWedges,
        0.0,
        StairBuildMode::HorizontalLayers,
        8.0});
    const auto mvBrushes = checkStairs(multiVert, tallBox, 16.0, false);
    const auto mhBrushes = checkStairs(multiHoriz, tallBox, 16.0, false);
    CHECK(std::abs(totalBrushesVolume(mvBrushes) - totalBrushesVolume(mhBrushes)) < 1.0);
  }
}

TEST_CASE("StairShapes.alien")
{
  for (const auto& box : Boxes)
  {
    for (const auto direction : Directions)
    {
      for (const auto depth : {0.0, 25.0, 60.0, 100.0})
      {
        for (const auto segments : {size_t{2}, size_t{4}, size_t{8}, size_t{16}})
        {
          for (const auto tips : {true, false})
          {
            const auto stepHeight = 16.0;
            const auto res = makeAlienStairs(
              box, AlienStairParams{stepHeight, direction, depth, segments, tips});
            CHECK(res.dropped == 0u);
            checkStairs(res, box, stepHeight, false);
          }
        }
      }
    }
  }

  SECTION("the C mirrors when the drag goes the other way")
  {
    for (const auto& box : Boxes)
    {
      for (const auto direction : Directions)
      {
        const auto axis = axisOf(direction);
        const auto center = box.center()[axis];
        const auto forward =
          makeAlienStairs(box, AlienStairParams{16.0, direction, 40.0, 4, true});
        const auto backward =
          makeAlienStairs(box, AlienStairParams{16.0, direction, 40.0, 4, false});
        CHECK(
          footprints(forward, true, axis, center)
          == footprints(backward, false, axis, center));
        if (forward.brushes.size() > forward.stepCount)
        {
          // a flight with a C (not one flattened to straight fronts) is not symmetric
          CHECK(
            footprints(forward, false, axis, center)
            != footprints(backward, false, axis, center));
        }
      }
    }
  }

  SECTION("two prongs at the end the drag went to, a round nose at the start")
  {
    const auto box = vm::bbox3d{{0, 0, 0}, {256, 128, 128}};
    const auto res =
      makeAlienStairs(box, AlienStairParams{16.0, StairPlanDirection::PosX, 40.0, 4, true});
    // tips toward +X: at the +X end the middle is empty and the sides are built
    CHECK_FALSE(planPointInside(res, vm::vec2d{250, 60}));
    CHECK(planPointInside(res, vm::vec2d{245, 1}));
    CHECK(planPointInside(res, vm::vec2d{245, 127}));
    // at the -X end the middle is built and the sides are empty
    CHECK(planPointInside(res, vm::vec2d{1, 63.5}));
    CHECK_FALSE(planPointInside(res, vm::vec2d{1, 1}));
    CHECK_FALSE(planPointInside(res, vm::vec2d{1, 127}));

    // the stairs still rise toward +X: the lowest step is at the round nose
    const auto lowest = std::ranges::find(res.stepOfBrush, size_t{0});
    REQUIRE(lowest != res.stepOfBrush.end());
    const auto& lowestPts = res.brushes[size_t(lowest - res.stepOfBrush.begin())];
    for (const auto& p : lowestPts)
    {
      CHECK(p.x() < 128.0);
    }
  }

  SECTION("odd curve piece counts span the full box length without a nose gap")
  {
    const auto box = vm::bbox3d{{0, 0, 0}, {256, 128, 64}};
    for (const auto segments : {size_t{3}, size_t{5}, size_t{7}})
    {
      for (const auto tips : {true, false})
      {
        const auto res = makeAlienStairs(
          box, AlienStairParams{16.0, StairPlanDirection::PosX, 50.0, segments, tips});
        CHECK(res.dropped == 0u);
        checkStairs(res, box, 16.0, false);

        auto minX = box.max.x();
        auto maxX = box.min.x();
        for (const auto& pts : res.brushes)
        {
          for (const auto& p : pts)
          {
            minX = std::min(minX, p.x());
            maxX = std::max(maxX, p.x());
          }
        }
        CHECK(std::abs(minX - box.min.x()) < 1e-6);
        CHECK(std::abs(maxX - box.max.x()) < 1e-6);
      }
    }
  }

  SECTION("narrow box falls back to straight steps instead of dropping all pieces")
  {
    const auto box = vm::bbox3d{{0, 0, 0}, {64, 0.5, 32}};
    const auto res = makeAlienStairs(
      box, AlienStairParams{16.0, StairPlanDirection::PosX, 25.0, 4, true});
    CHECK(res.dropped == 0u);
    CHECK(res.brushes.size() == 2u);
    checkStairs(res, box, 16.0, false);
  }

  SECTION("tall alien flights keep all curve pieces")
  {
    const auto builder = BrushBuilder{MapFormat::Standard, vm::bbox3d{131072.0}};

    for (const auto& [height, depthPercent] :
         std::array<std::pair<double, double>, 4>{
           {{512.0, 25.0}, {16384.0, 25.0}, {16384.0, 35.0}, {65536.0, 25.0}}})
    {
      CAPTURE(height, depthPercent);
      const auto stepHeight = height / 32.0;
      const auto box = vm::bbox3d{{0, 0, 0}, {512, 256, height}};
      const auto res = makeAlienStairs(
        box, AlienStairParams{stepHeight, StairPlanDirection::PosX, depthPercent, 16, true});
      CHECK(res.stepCount == 32u);
      CHECK(res.dropped == 0u);
      REQUIRE(res.brushes.size() == 512u);

      for (const auto& pts : res.brushes)
      {
        auto brushRes = builder.createBrush(pts, "stone");
        REQUIRE(brushRes.is_success());
        const auto& brush = brushRes.value();
        CHECK(brush.closed());
        CHECK(brush.faceCount() == 6u);
        CHECK(brush.vertexCount() == 8u);
        CHECK(box.expand(1e-4).contains(brush.bounds()));
        for (const auto* edge : brush.edges())
        {
          CHECK(vm::length(edge->vector()) >= StairMinFeature - 1e-4);
        }
      }
    }
  }

  SECTION("alien horizontal layers and floating modes preserve exact volume and zero overlap")
  {
    const auto box = vm::bbox3d{{0, 0, 0}, {256, 128, 128}};
    for (const auto direction : Directions)
    {
      for (const auto tips : {true, false})
      {
        const auto vertRes = makeAlienStairs(
          box,
          AlienStairParams{
            16.0, direction, 35.0, 6, tips, StairBuildMode::VerticalColumns, 8.0});
        const auto horizRes = makeAlienStairs(
          box,
          AlienStairParams{
            16.0, direction, 35.0, 6, tips, StairBuildMode::HorizontalLayers, 8.0});
        const auto floatRes = makeAlienStairs(
          box,
          AlienStairParams{
            16.0, direction, 35.0, 6, tips, StairBuildMode::Floating, 8.0});

        CHECK(vertRes.dropped == 0u);
        CHECK(horizRes.dropped == 0u);
        CHECK(floatRes.dropped == 0u);
        CHECK(horizRes.brushes.size() == vertRes.brushes.size());
        CHECK(floatRes.brushes.size() == vertRes.brushes.size());

        const auto vertBrushes = checkStairs(vertRes, box, 16.0, false);
        const auto horizBrushes = checkStairs(horizRes, box, 16.0, false);
        const auto floatBrushes = checkStairs(floatRes, box, 16.0, false);

        CHECK(
          std::abs(totalBrushesVolume(vertBrushes) - totalBrushesVolume(horizBrushes))
          < 1e-2);

        for (size_t b = 0; b < floatBrushes.size(); ++b)
        {
          const auto top = stairStepTop(box, 16.0, floatRes.stepOfBrush[b]);
          CHECK(std::abs(floatBrushes[b].bounds().min.z() - std::max(0.0, top - 8.0)) < 1e-6);
        }
      }
    }
  }
}

namespace
{

struct EnclosedCheckResult
{
  std::vector<Brush> stepBrushes;
  std::vector<Brush> wallBrushes;
};

EnclosedCheckResult checkEnclosedStairs(
  const StairShapeResult& res,
  const vm::bbox3d& box,
  const double stepHeight,
  const bool allowStepSelfOverlap)
{
  const vm::bbox3d worldBounds{16384.0};
  const auto builder = BrushBuilder{MapFormat::Standard, worldBounds};

  CHECK(res.stepCount == stairStepCount(box, stepHeight));
  REQUIRE(res.brushes.size() == res.stepOfBrush.size());

  auto out = EnclosedCheckResult{};
  auto stepPolys = std::vector<Polyhedron3>{};
  auto wallPolys = std::vector<Polyhedron3>{};
  auto steps = std::set<size_t>{};

  for (size_t b = 0; b < res.brushes.size(); ++b)
  {
    const auto& pts = res.brushes[b];
    auto brushRes = builder.createBrush(pts, "stone");
    REQUIRE(brushRes.is_success());
    auto brush = std::move(brushRes).value();
    CHECK(brush.closed());
    CHECK(brush.faceCount() >= 5u);
    CHECK(brush.vertexCount() == pts.size());
    for (const auto* edge : brush.edges())
    {
      CHECK(vm::length(edge->vector()) >= StairMinFeature - 1e-6);
    }
    for (const auto& v : brush.vertexPositions())
    {
      for (size_t i = 0; i < 3; ++i)
      {
        CHECK(v[i] >= box.min[i] - 1e-6);
        CHECK(v[i] <= box.max[i] + 1e-6);
      }
    }

    const auto step = res.stepOfBrush[b];
    if (step < res.stepCount)
    {
      CHECK(
        std::abs(brush.bounds().max.z() - stairStepTop(box, stepHeight, step)) < 1e-6);
      steps.insert(step);
      stepPolys.emplace_back(brush.vertexPositions());
      out.stepBrushes.push_back(std::move(brush));
    }
    else
    {
      CHECK(step == res.stepCount);
      wallPolys.emplace_back(brush.vertexPositions());
      out.wallBrushes.push_back(std::move(brush));
    }
  }

  if (res.dropped == 0u && !out.stepBrushes.empty())
  {
    CHECK(steps.size() == res.stepCount);
  }

  // Zero overlap between walls and steps
  for (size_t wi = 0; wi < wallPolys.size(); ++wi)
  {
    for (size_t si = 0; si < stepPolys.size(); ++si)
    {
      if (!boundsOverlap(out.wallBrushes[wi].bounds(), out.stepBrushes[si].bounds()))
      {
        continue;
      }
      const auto inter = wallPolys[wi].intersect(stepPolys[si]);
      CHECK(polyhedronVolume(inter) <= 0.05);
    }
    // Zero overlap among wall brushes themselves
    for (size_t wj = wi + 1; wj < wallPolys.size(); ++wj)
    {
      if (!boundsOverlap(out.wallBrushes[wi].bounds(), out.wallBrushes[wj].bounds()))
      {
        continue;
      }
      const auto inter = wallPolys[wi].intersect(wallPolys[wj]);
      CHECK(polyhedronVolume(inter) <= 0.05);
    }
  }

  if (!allowStepSelfOverlap)
  {
    for (size_t i = 0; i < stepPolys.size(); ++i)
    {
      for (size_t j = i + 1; j < stepPolys.size(); ++j)
      {
        if (!boundsOverlap(out.stepBrushes[i].bounds(), out.stepBrushes[j].bounds()))
        {
          continue;
        }
        const auto inter = stepPolys[i].intersect(stepPolys[j]);
        CHECK(polyhedronVolume(inter) <= 0.05);
      }
    }
  }

  return out;
}

bool pointInsideAnyBrush3D(const std::vector<Brush>& brushes, const vm::vec3d& pt)
{
  for (const auto& brush : brushes)
  {
    if (brush.containsPoint(pt))
    {
      return true;
    }
  }
  return false;
}

} // namespace

TEST_CASE("StairShapes.enclosedSquare")
{
  const auto box = vm::bbox3d{{0, 0, 0}, {128, 128, 64}};
  for (const auto direction : Directions)
  {
    const auto axis = axisOf(direction);
    const auto lateral = 1u - axis;
    for (const auto mode :
         {StairBuildMode::HorizontalLayers,
          StairBuildMode::VerticalColumns,
          StairBuildMode::Floating})
    {
      const auto res = makeSquareStairs(
        box, SquareStairParams{16.0, direction, mode, 8.0, true});
      CHECK(res.dropped == 0u);
      const auto checked = checkEnclosedStairs(res, box, 16.0, false);
      REQUIRE(checked.stepBrushes.size() == 4u);
      REQUIRE(checked.wallBrushes.size() == 2u);

      // Both walls span full height and full stair axis length, 16u thick on lateral sides
      for (const auto& wall : checked.wallBrushes)
      {
        CHECK(std::abs(wall.bounds().min.z() - box.min.z()) < 1e-6);
        CHECK(std::abs(wall.bounds().max.z() - box.max.z()) < 1e-6);
        CHECK(std::abs(wall.bounds().min[axis] - box.min[axis]) < 1e-6);
        CHECK(std::abs(wall.bounds().max[axis] - box.max[axis]) < 1e-6);
        CHECK(std::abs(wall.bounds().size()[lateral] - 16.0) < 1e-6);
      }

      // Steps are recessed strictly between the two walls
      for (const auto& step : checked.stepBrushes)
      {
        CHECK(std::abs(step.bounds().min[lateral] - (box.min[lateral] + 16.0)) < 1e-6);
        CHECK(std::abs(step.bounds().max[lateral] - (box.max[lateral] - 16.0)) < 1e-6);
      }

      // Entrance and exit along stair axis center remain completely open (no wall blocking)
      auto entryPt = vm::vec3d{64.0, 64.0, 32.0};
      entryPt[axis] = box.min[axis] + 1.0;
      auto exitPt = vm::vec3d{64.0, 64.0, 60.0};
      exitPt[axis] = box.max[axis] - 1.0;
      CHECK_FALSE(pointInsideAnyBrush3D(checked.wallBrushes, entryPt));
      CHECK_FALSE(pointInsideAnyBrush3D(checked.wallBrushes, exitPt));
    }
  }
}

TEST_CASE("StairShapes.enclosedAlien")
{
  const auto box = vm::bbox3d{{0, 0, 0}, {256, 128, 64}};
  for (const auto direction : Directions)
  {
    const auto axis = axisOf(direction);
    for (const auto mode :
         {StairBuildMode::HorizontalLayers,
          StairBuildMode::VerticalColumns,
          StairBuildMode::Floating})
    {
      const auto res = makeAlienStairs(
        box, AlienStairParams{16.0, direction, 30.0, 4, true, mode, 8.0, true});
      CHECK(res.dropped == 0u);
      const auto checked = checkEnclosedStairs(res, box, 16.0, false);
      REQUIRE(checked.wallBrushes.size() == 2u);
      CHECK(!checked.stepBrushes.empty());

      for (const auto& wall : checked.wallBrushes)
      {
        CHECK(std::abs(wall.bounds().min.z() - box.min.z()) < 1e-6);
        CHECK(std::abs(wall.bounds().max.z() - box.max.z()) < 1e-6);
        CHECK(std::abs(wall.bounds().min[axis] - box.min[axis]) < 1e-6);
        CHECK(std::abs(wall.bounds().max[axis] - box.max[axis]) < 1e-6);
      }

      // Center corridor along entry and exit remains open (unblocked by walls)
      auto entryPt = box.center();
      entryPt[axis] = box.min[axis] + 1.0;
      auto exitPt = box.center();
      exitPt[axis] = box.max[axis] - 1.0;
      CHECK_FALSE(pointInsideAnyBrush3D(checked.wallBrushes, entryPt));
      CHECK_FALSE(pointInsideAnyBrush3D(checked.wallBrushes, exitPt));
    }
  }
}

TEST_CASE("StairShapes.enclosedSpiral")
{
  const auto box = vm::bbox3d{{-64, -64, 0}, {64, 64, 128}};

  SECTION("single and partial turns leave bottom entry and top exit open")
  {
    for (const auto shape :
         {SpiralStepShape::BoxWedges,
          SpiralStepShape::CircleWedges,
          SpiralStepShape::RotatedBlocks})
    {
      for (const auto mode :
           {StairBuildMode::HorizontalLayers,
            StairBuildMode::VerticalColumns,
            StairBuildMode::Floating})
      {
        for (const auto turn : {180.0, 360.0})
        {
          for (const auto clockwise : {false, true})
          {
            const auto res = makeSpiralStairs(
              box,
              SpiralStairParams{
                16.0,
                StairPlanDirection::PosX,
                turn,
                clockwise,
                shape,
                0.0,
                mode,
                8.0,
                true});
            CHECK(res.dropped == 0u);
            const auto checked = checkEnclosedStairs(
              res, box, 16.0, shape == SpiralStepShape::RotatedBlocks);
            REQUIRE(!checked.wallBrushes.empty());
            for (const auto& wall : checked.wallBrushes)
            {
              CHECK(std::abs(wall.bounds().min.z() - box.min.z()) < 1e-6);
              CHECK(std::abs(wall.bounds().max.z() - box.max.z()) < 1e-6);
            }

            const double sign = clockwise ? -1.0 : 1.0;
            const double deltaRad = vm::to_radians(turn) / 8.0;
            // Step 0 midpoint angle on outer perimeter -> open bottom entry
            const double entryAngle = sign * 0.5 * deltaRad;
            const auto entryPt =
              vm::vec3d{56.0 * std::cos(entryAngle), 56.0 * std::sin(entryAngle), 8.0};
            CHECK_FALSE(pointInsideAnyBrush3D(checked.wallBrushes, entryPt));

            // Step 7 midpoint angle on outer perimeter -> open top exit
            const double exitAngle = sign * 7.5 * deltaRad;
            const auto exitPt =
              vm::vec3d{56.0 * std::cos(exitAngle), 56.0 * std::sin(exitAngle), 120.0};
            CHECK_FALSE(pointInsideAnyBrush3D(checked.wallBrushes, exitPt));

            // Middle step (step 3) midpoint angle on outer perimeter -> enclosed by wall
            const double midAngle = sign * 3.5 * deltaRad;
            const auto midPt =
              vm::vec3d{56.0 * std::cos(midAngle), 56.0 * std::sin(midAngle), 64.0};
            CHECK(pointInsideAnyBrush3D(checked.wallBrushes, midPt));
          }
        }
      }
    }
  }

  SECTION("multi-turn spiral wraps 360 degrees with entry doorway and top exit opening")
  {
    const auto tallBox = vm::bbox3d{{-64, -64, 0}, {64, 64, 256}};
    for (const auto shape :
         {SpiralStepShape::BoxWedges,
          SpiralStepShape::CircleWedges,
          SpiralStepShape::RotatedBlocks})
    {
      for (const auto turn : {540.0, 720.0})
      {
        for (const auto clockwise : {false, true})
        {
          const auto res = makeSpiralStairs(
            tallBox,
            SpiralStairParams{
              16.0,
              StairPlanDirection::PosX,
              turn,
              clockwise,
              shape,
              0.0,
              StairBuildMode::VerticalColumns,
              8.0,
              true});
          CHECK(res.dropped == 0u);
          const auto checked = checkEnclosedStairs(
            res, tallBox, 16.0, shape == SpiralStepShape::RotatedBlocks);
          REQUIRE(!checked.wallBrushes.empty());

          const double sign = clockwise ? -1.0 : 1.0;
          const double deltaRad = vm::to_radians(turn) / 16.0;

          // Step 0 ground-level doorway is open at z = 8, enclosed above entryDoorTop at z = 200
          const double entryAngle = sign * 0.5 * deltaRad;
          const auto entryLowPt =
            vm::vec3d{56.0 * std::cos(entryAngle), 56.0 * std::sin(entryAngle), 8.0};
          const auto entryHighPt =
            vm::vec3d{56.0 * std::cos(entryAngle), 56.0 * std::sin(entryAngle), 200.0};
          CHECK_FALSE(pointInsideAnyBrush3D(checked.wallBrushes, entryLowPt));
          CHECK(pointInsideAnyBrush3D(checked.wallBrushes, entryHighPt));

          // Top exit (step 15) is open above exitFloor (z = 248) and enclosed below (z = 32)
          const double exitAngle = sign * 15.5 * deltaRad;
          const auto exitHighPt =
            vm::vec3d{56.0 * std::cos(exitAngle), 56.0 * std::sin(exitAngle), 248.0};
          const auto exitLowPt =
            vm::vec3d{56.0 * std::cos(exitAngle), 56.0 * std::sin(exitAngle), 32.0};
          CHECK_FALSE(pointInsideAnyBrush3D(checked.wallBrushes, exitHighPt));
          CHECK(pointInsideAnyBrush3D(checked.wallBrushes, exitLowPt));
        }
      }
    }
  }
}

TEST_CASE("StairShapes.enclosedSmallBoundsDegradeGracefully")
{
  const auto tinyBox = vm::bbox3d{{0, 0, 0}, {1.5, 1.5, 16}};
  const auto sqRes = makeSquareStairs(
    tinyBox,
    SquareStairParams{
      16.0, StairPlanDirection::PosX, StairBuildMode::HorizontalLayers, 8.0, true});
  CHECK(sqRes.dropped == 0u);
  const auto sqChecked = checkEnclosedStairs(sqRes, tinyBox, 16.0, false);
  CHECK(sqChecked.wallBrushes.empty());

  const auto alienRes = makeAlienStairs(
    tinyBox,
    AlienStairParams{
      16.0, StairPlanDirection::PosX, 25.0, 4, true, StairBuildMode::VerticalColumns, 8.0, true});
  CHECK(alienRes.dropped == 0u);
  const auto alienChecked = checkEnclosedStairs(alienRes, tinyBox, 16.0, false);
  CHECK(alienChecked.wallBrushes.empty());

  const auto spiralRes = makeSpiralStairs(
    tinyBox,
    SpiralStairParams{
      16.0,
      StairPlanDirection::PosX,
      360.0,
      false,
      SpiralStepShape::CircleWedges,
      0.0,
      StairBuildMode::VerticalColumns,
      8.0,
      true});
  const auto spiralChecked = checkEnclosedStairs(spiralRes, tinyBox, 16.0, false);
  CHECK(spiralChecked.wallBrushes.empty());
}

TEST_CASE("StairShapes.enclosedSpiralNonSquareAndNonMultipleHeight")
{
  SECTION("non-square 256x64 enclosed spiral has zero 3D overlap and clean seams")
  {
    const auto wideBox = vm::bbox3d{{-128, -32, 0}, {128, 32, 128}};
    for (const auto shape :
         {SpiralStepShape::CircleWedges, SpiralStepShape::RotatedBlocks})
    {
      for (const auto mode :
           {StairBuildMode::HorizontalLayers,
            StairBuildMode::VerticalColumns,
            StairBuildMode::Floating})
      {
        const auto res = makeSpiralStairs(
          wideBox,
          SpiralStairParams{
            16.0,
            StairPlanDirection::PosX,
            360.0,
            false,
            shape,
            0.0,
            mode,
            8.0,
            true});
        CHECK(res.dropped == 0u);
        const auto checked = checkEnclosedStairs(
          res, wideBox, 16.0, shape == SpiralStepShape::RotatedBlocks);
        CHECK(!checked.wallBrushes.empty());
      }
    }
  }

  SECTION("multi-turn spiral with non-multiple height keeps exact doorway headroom")
  {
    // Height = 196 with stepHeight = 16 -> 13 steps (top step is 4u tall: [192, 196])
    const auto oddBox = vm::bbox3d{{-64, -64, 0}, {64, 64, 196}};
    for (const auto mode :
         {StairBuildMode::HorizontalLayers,
          StairBuildMode::VerticalColumns,
          StairBuildMode::Floating})
    {
      const auto res = makeSpiralStairs(
        oddBox,
        SpiralStairParams{
          16.0,
          StairPlanDirection::PosX,
          540.0,
          false,
          SpiralStepShape::CircleWedges,
          0.0,
          mode,
          8.0,
          true});
      CHECK(res.dropped == 0u);
      const auto checked = checkEnclosedStairs(res, oddBox, 16.0, false);
      CHECK(!checked.wallBrushes.empty());
    }
  }
}

} // namespace tb::mdl

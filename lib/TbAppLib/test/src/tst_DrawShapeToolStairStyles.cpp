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

#include "Observer.h"
#include "mdl/Brush.h"
#include "mdl/CatchConfig.h"
#include "ui/DrawShapeToolExtensions.h"
#include "ui/DrawShapeToolParameters.h"
#include "ui/MapDocumentFixture.h"

#include "vm/bbox.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <set>
#include <utility>
#include <vector>

namespace tb::ui
{
namespace
{

using StairStyle = DrawShapeToolParameters::StairStyle;
using StairStepLayout = DrawShapeToolParameters::StairStepLayout;
using StairDirection = DrawShapeToolParameters::StairDirection;
using SpiralStepShape = DrawShapeToolParameters::SpiralStepShape;

std::vector<vm::bbox3d> brushBounds(const std::vector<mdl::Brush>& brushes)
{
  auto result = std::vector<vm::bbox3d>{};
  for (const auto& brush : brushes)
  {
    result.push_back(brush.bounds());
  }
  return result;
}

void checkInside(const std::vector<mdl::Brush>& brushes, const vm::bbox3d& box)
{
  for (const auto& brush : brushes)
  {
    CHECK(brush.closed());
    for (const auto& v : brush.vertexPositions())
    {
      for (size_t i = 0; i < 3; ++i)
      {
        CHECK(v[i] >= box.min[i] - 1e-6);
        CHECK(v[i] <= box.max[i] + 1e-6);
      }
    }
  }
}

std::set<double> topHeights(const std::vector<mdl::Brush>& brushes)
{
  auto result = std::set<double>{};
  for (const auto& brush : brushes)
  {
    result.insert(std::round(brush.bounds().max.z() * 1000.0) / 1000.0);
  }
  return result;
}

} // namespace

TEST_CASE("DrawShapeToolStairsExtension.orthogonalStylesAndModes")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto extension = DrawShapeToolStairsExtension{document};
  auto parameters = DrawShapeToolParameters{};
  parameters.setStepHeight(16.0);

  SECTION("solid square stairs do not change with spiral, alien, or floating thickness")
  {
    const auto bounds = vm::bbox3d{{-40, 8, 0}, {88, 72, 100}};
    for (const auto layout :
         {StairStepLayout::HorizontalLayers, StairStepLayout::VerticalColumns})
    {
      for (const auto direction :
           {StairDirection::PosX,
            StairDirection::NegX,
            StairDirection::PosY,
            StairDirection::NegY})
      {
        auto fresh = DrawShapeToolParameters{};
        fresh.setStepHeight(16.0);
        fresh.setStairStyle(StairStyle::Square);
        fresh.setStairStepLayout(layout);
        fresh.setStairFloating(false);
        fresh.setStairDirection(direction);
        fresh.setStairDragDirection(vm::vec3d{1, 1, 1});
        const auto before = extension.createBrushes(bounds, fresh);
        REQUIRE(before.is_success());

        fresh.setStairThickness(40.0);
        fresh.setSpiralTurn(900.0);
        fresh.setSpiralClockwise(true);
        fresh.setSpiralStepShape(SpiralStepShape::RotatedBlocks);
        fresh.setSpiralInnerRadius(12.0);
        fresh.setAlienDepth(70.0);
        fresh.setAlienSegments(9);
        fresh.setStairDragDirection(vm::vec3d{0, 0, 0});
        const auto after = extension.createBrushes(bounds, fresh);
        REQUIRE(after.is_success());

        CHECK(brushBounds(before.value()) == brushBounds(after.value()));
        CHECK(before.value().size() == 7u);
      }
    }
  }

  SECTION("all 9 combinations of style x build mode build flights inside the box")
  {
    for (const auto& bounds :
         {vm::bbox3d{{0, 0, 0}, {128, 64, 64}},
          vm::bbox3d{{-256, -256, 0}, {256, 256, 512}},
          vm::bbox3d{{0, 0, 0}, {32, 32, 8}}})
    {
      for (const auto style : {StairStyle::Square, StairStyle::Spiral, StairStyle::Alien})
      {
        parameters.setStairStyle(style);
        for (const auto floating : {false, true})
        {
          parameters.setStairFloating(floating);
          for (const auto layout :
               {StairStepLayout::HorizontalLayers, StairStepLayout::VerticalColumns})
          {
            parameters.setStairStepLayout(layout);
            const auto result = extension.createBrushes(bounds, parameters);
            REQUIRE(result.is_success());
            REQUIRE(!result.value().empty());
            checkInside(result.value(), bounds);

            const auto numSteps = size_t(std::ceil(bounds.size().z() / 16.0));
            CHECK(topHeights(result.value()).size() == numSteps);
          }
        }
      }
    }
  }

  SECTION("floating steps are Thickness tall for Square, Spiral, and Alien styles")
  {
    const auto bounds = vm::bbox3d{{0, 0, 0}, {128, 64, 64}};
    parameters.setStairFloating(true);
    parameters.setStairThickness(4.0);

    parameters.setStairStyle(StairStyle::Square);
    const auto squareResult = extension.createBrushes(bounds, parameters);
    REQUIRE(squareResult.is_success());
    REQUIRE(squareResult.value().size() == 4u);
    for (size_t i = 0; i < 4u; ++i)
    {
      CHECK(
        squareResult.value()[i].bounds()
        == vm::bbox3d{
          {32.0 * double(i), 0.0, 16.0 * double(i + 1) - 4.0},
          {32.0 * double(i + 1), 64.0, 16.0 * double(i + 1)}});
    }

    for (const auto style : {StairStyle::Spiral, StairStyle::Alien})
    {
      parameters.setStairStyle(style);
      const auto result = extension.createBrushes(bounds, parameters);
      REQUIRE(result.is_success());
      REQUIRE(!result.value().empty());
      for (const auto& brush : result.value())
      {
        CHECK(std::abs(brush.bounds().size().z() - 4.0) < 1e-6);
      }
    }
  }

  SECTION("the alien stairs follow the drag")
  {
    const auto bounds = vm::bbox3d{{0, 0, 0}, {256, 128, 64}};
    parameters.setStairStyle(StairStyle::Alien);
    parameters.setStairStepLayout(StairStepLayout::VerticalColumns);
    parameters.setStairFloating(false);
    parameters.setAlienDepth(40.0);

    parameters.setStairDragDirection(vm::vec3d{1, 1, 1});
    const auto forward = extension.createBrushes(bounds, parameters);
    parameters.setStairDragDirection(vm::vec3d{0, 1, 1});
    const auto backward = extension.createBrushes(bounds, parameters);
    REQUIRE(forward.is_success());
    REQUIRE(backward.is_success());

    const auto footprints = [](const std::vector<mdl::Brush>& brushes, const bool mirror) {
      auto result = std::multiset<std::vector<long>>{};
      for (const auto& brush : brushes)
      {
        auto plan = std::set<std::pair<long, long>>{};
        for (const auto& v : brush.vertexPositions())
        {
          plan.emplace(
            std::lround((mirror ? 256.0 - v.x() : v.x()) * 100.0),
            std::lround(v.y() * 100.0));
        }
        auto flat = std::vector<long>{};
        for (const auto& [x, y] : plan)
        {
          flat.push_back(x);
          flat.push_back(y);
        }
        result.insert(flat);
      }
      return result;
    };
    CHECK(footprints(forward.value(), true) == footprints(backward.value(), false));
    CHECK(footprints(forward.value(), false) != footprints(backward.value(), false));

    parameters.setStairDragDirection(vm::vec3d{1, 0, 1});
    const auto sideways = extension.createBrushes(bounds, parameters);
    REQUIRE(sideways.is_success());
    CHECK(brushBounds(sideways.value()) == brushBounds(forward.value()));
  }

  SECTION("parameters notify only on change; the drag direction never notifies")
  {
    auto parametersDidChange = Observer<>{parameters.parametersDidChangeNotifier};

    parameters.setStairStyle(parameters.stairStyle());
    parameters.setStairStepLayout(parameters.stairStepLayout());
    parameters.setStairFloating(parameters.stairFloating());
    parameters.setStairThickness(parameters.stairThickness());
    parameters.setSpiralTurn(parameters.spiralTurn());
    parameters.setSpiralClockwise(parameters.spiralClockwise());
    parameters.setSpiralStepShape(parameters.spiralStepShape());
    parameters.setSpiralInnerRadius(parameters.spiralInnerRadius());
    parameters.setAlienDepth(parameters.alienDepth());
    parameters.setAlienSegments(parameters.alienSegments());
    CHECK(parametersDidChange.notifications.empty());

    parameters.setStairDragDirection(vm::vec3d{0, 0, 0});
    CHECK(parametersDidChange.notifications.empty());

    parameters.setStairStyle(StairStyle::Spiral);
    parameters.setStairStepLayout(StairStepLayout::VerticalColumns);
    parameters.setStairFloating(true);
    parameters.setStairThickness(12.0);
    parameters.setSpiralTurn(180.0);
    parameters.setSpiralClockwise(true);
    parameters.setSpiralStepShape(SpiralStepShape::CircleWedges);
    parameters.setSpiralInnerRadius(8.0);
    parameters.setAlienDepth(10.0);
    parameters.setAlienSegments(6);
    CHECK(parametersDidChange.notifications.size() == 10u);
  }

  SECTION("defaults")
  {
    const auto defaults = DrawShapeToolParameters{};
    CHECK(defaults.stairStyle() == StairStyle::Square);
    CHECK(defaults.stairStepLayout() == StairStepLayout::HorizontalLayers);
    CHECK_FALSE(defaults.stairFloating());
    CHECK(defaults.stairThickness() == 8.0);
    CHECK(defaults.spiralTurn() == 360.0);
    CHECK_FALSE(defaults.spiralClockwise());
    CHECK(defaults.spiralStepShape() == SpiralStepShape::BoxWedges);
    CHECK(defaults.spiralInnerRadius() == 0.0);
    CHECK(defaults.alienDepth() == 25.0);
    CHECK(defaults.alienSegments() == 4u);
  }
}

} // namespace tb::ui

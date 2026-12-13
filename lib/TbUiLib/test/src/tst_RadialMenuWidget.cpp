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

#include "ui/CatchConfig.h"
#include "ui/RadialMenuWidget.h"

#include <cmath>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

constexpr double Pi = 3.14159265358979323846;
constexpr double TwoPi = 2.0 * Pi;

std::vector<RadialMenuSector> makeSevenTestSectors(int& directCount, int& disabledCount)
{
  auto sectors = std::vector<RadialMenuSector>{};
  for (int i = 0; i < 7; ++i)
  {
    auto sector = RadialMenuSector{};
    sector.label = QString{"Sector %1"}.arg(i);
    if (i == 0)
    {
      sector.enabled = true;
      sector.callback = [&directCount]() { ++directCount; };
    }
    else if (i == 1)
    {
      sector.enabled = false;
      sector.callback = [&disabledCount]() { ++disabledCount; };
    }
    else if (i == 2)
    {
      auto child = RadialMenuAction{};
      child.label = QStringLiteral("Child");
      sector.items.push_back(std::move(child));
    }
    sectors.push_back(std::move(sector));
  }
  return sectors;
}

} // namespace

TEST_CASE("RadialMenuWidget")
{
  int directCount = 0;
  int disabledCount = 0;
  auto widget = RadialMenuWidget{makeSevenTestSectors(directCount, disabledCount), nullptr};
  const auto center = QPointF{widget.width() * 0.5, widget.height() * 0.5};

  SECTION("sectorAt maps cancel zone, outer margin, and 7 clockwise sectors from 12 o'clock")
  {
    // Center cancel disc returns -1
    CHECK(widget.sectorAt(center) == -1);
    CHECK(widget.sectorAt(center + QPointF{0.0, -(RadialMenuWidget::InnerRadius - 2.0)}) == -1);

    // Outside outer radius returns -1
    CHECK(widget.sectorAt(center + QPointF{0.0, -(RadialMenuWidget::OuterRadius + 4.0)}) == -1);

    // Midpoint of each of the 7 sectors clockwise starting at 12 o'clock (-pi/2)
    const double midRadius =
      (RadialMenuWidget::InnerRadius + RadialMenuWidget::OuterRadius) * 0.5;
    const double step = TwoPi / 7.0;
    for (int i = 0; i < 7; ++i)
    {
      const double angle = -Pi * 0.5 + static_cast<double>(i) * step;
      const auto pt =
        center + QPointF{std::cos(angle) * midRadius, std::sin(angle) * midRadius};
      CAPTURE(i);
      CHECK(widget.sectorAt(pt) == i);
    }
  }

  SECTION("clampedTopLeftForCenter centers inside bounds and clamps near screen edges")
  {
    const auto avail = QRect{100, 50, 800, 600};
    const auto sz = QSize{300, 300};

    // Interior center
    CHECK(
      RadialMenuWidget::clampedTopLeftForCenter(QPoint{500, 350}, sz, avail)
      == QPoint{350, 200});

    // Near top-left edge clamps to avail.topLeft()
    CHECK(
      RadialMenuWidget::clampedTopLeftForCenter(QPoint{110, 60}, sz, avail)
      == QPoint{100, 50});

    // Near bottom-right edge clamps so widget stays completely inside avail
    CHECK(
      RadialMenuWidget::clampedTopLeftForCenter(QPoint{895, 645}, sz, avail)
      == QPoint{600, 350});
  }

  SECTION("triggerSectorForTesting invokes enabled callbacks and rejects invalid/disabled")
  {
    CHECK(widget.triggerSectorForTesting(0));
    CHECK(directCount == 1);

    // Disabled sector with callback
    CHECK_FALSE(widget.triggerSectorForTesting(1));
    CHECK(disabledCount == 0);

    // Submenu sector with no direct callback
    CHECK_FALSE(widget.triggerSectorForTesting(2));

    // Out-of-range indices
    CHECK_FALSE(widget.triggerSectorForTesting(-1));
    CHECK_FALSE(widget.triggerSectorForTesting(7));
  }
}

} // namespace tb::ui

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

#include <QAction>
#include <QApplication>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QTimer>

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

  SECTION("triggering 1-level and 2-level nested submenu actions defers dismiss and runs callback cleanly")
  {
    int leaf1Count = 0;
    int leaf2Count = 0;
    bool visibleDuringLeaf1 = true;
    bool submenuActiveDuringLeaf1 = true;
    bool visibleDuringLeaf2 = true;
    bool submenuActiveDuringLeaf2 = true;

    RadialMenuWidget* menuPtr = nullptr;

    auto makeNestedSectors = [&]() {
      auto sectors = std::vector<RadialMenuSector>{};
      for (int i = 0; i < 4; ++i)
      {
        auto sector = RadialMenuSector{};
        sector.label = QString{"Sector %1"}.arg(i);
        if (i == 2)
        {
          auto leaf1 = RadialMenuAction{};
          leaf1.label = QStringLiteral("Leaf 1");
          leaf1.callback = [&]() {
            ++leaf1Count;
            if (menuPtr)
            {
              visibleDuringLeaf1 = menuPtr->isVisible();
              submenuActiveDuringLeaf1 = menuPtr->activeSubmenu() != nullptr;
            }
          };
          sector.items.push_back(std::move(leaf1));

          auto nestedGroup = RadialMenuAction{};
          nestedGroup.label = QStringLiteral("Nested Group");

          auto leaf2 = RadialMenuAction{};
          leaf2.label = QStringLiteral("Nested Leaf 2");
          leaf2.callback = [&]() {
            ++leaf2Count;
            if (menuPtr)
            {
              visibleDuringLeaf2 = menuPtr->isVisible();
              submenuActiveDuringLeaf2 = menuPtr->activeSubmenu() != nullptr;
            }
          };
          nestedGroup.submenu.push_back(std::move(leaf2));
          sector.items.push_back(std::move(nestedGroup));
        }
        sectors.push_back(std::move(sector));
      }
      return sectors;
    };

    auto menu = RadialMenuWidget{makeNestedSectors(), nullptr};
    menu.setAttribute(Qt::WA_DontShowOnScreen, true);
    menuPtr = &menu;

    // 1-level submenu action trigger
    QTimer::singleShot(0, &menu, [&]() {
      menu.openSubmenuForTesting(2);
      auto* submenu = menu.activeSubmenu();
      REQUIRE(submenu != nullptr);
      QAction* leaf1Act = nullptr;
      for (auto* act : submenu->actions())
      {
        if (act->text() == QStringLiteral("Leaf 1"))
        {
          leaf1Act = act;
          break;
        }
      }
      REQUIRE(leaf1Act != nullptr);
      leaf1Act->trigger();
    });
    QTimer::singleShot(2000, &menu, &RadialMenuWidget::dismiss);
    menu.exec(QPoint{400, 400});
    QApplication::processEvents();

    CHECK(leaf1Count == 1);
    CHECK_FALSE(visibleDuringLeaf1);
    CHECK_FALSE(submenuActiveDuringLeaf1);
    CHECK(menu.activeSubmenu() == nullptr);

    // 2-level nested submenu action trigger
    QTimer::singleShot(0, &menu, [&]() {
      menu.openSubmenuForTesting(2);
      auto* submenu = menu.activeSubmenu();
      REQUIRE(submenu != nullptr);
      QMenu* nestedMenu = nullptr;
      for (auto* act : submenu->actions())
      {
        if (act->menu() && act->text() == QStringLiteral("Nested Group"))
        {
          nestedMenu = act->menu();
          break;
        }
      }
      REQUIRE(nestedMenu != nullptr);
      QAction* leaf2Act = nullptr;
      for (auto* act : nestedMenu->actions())
      {
        if (act->text() == QStringLiteral("Nested Leaf 2"))
        {
          leaf2Act = act;
          break;
        }
      }
      REQUIRE(leaf2Act != nullptr);
      leaf2Act->trigger();
    });
    QTimer::singleShot(2000, &menu, &RadialMenuWidget::dismiss);
    menu.exec(QPoint{400, 400});
    QApplication::processEvents();

    CHECK(leaf2Count == 1);
    CHECK_FALSE(visibleDuringLeaf2);
    CHECK_FALSE(submenuActiveDuringLeaf2);
    CHECK(menu.activeSubmenu() == nullptr);
  }

  SECTION("switching sectors, hovering center disc, Escape, outside click, and repeated exec are safe")
  {
    int directFired = 0;
    int leafFired = 0;

    auto makeSectors = [&]() {
      auto sectors = std::vector<RadialMenuSector>{};
      for (int i = 0; i < 4; ++i)
      {
        auto sector = RadialMenuSector{};
        sector.label = QString{"S%1"}.arg(i);
        if (i == 0)
        {
          sector.callback = [&]() { ++directFired; };
        }
        else if (i == 2 || i == 3)
        {
          auto act = RadialMenuAction{};
          act.label = QString{"Item %1"}.arg(i);
          act.callback = [&]() { ++leafFired; };
          sector.items.push_back(std::move(act));
        }
        sectors.push_back(std::move(sector));
      }
      return sectors;
    };

    auto menu = RadialMenuWidget{makeSectors(), nullptr};
    menu.setAttribute(Qt::WA_DontShowOnScreen, true);

    const auto sectorLocalPos = [&](const int idx) {
      const auto c = QPointF{menu.width() * 0.5, menu.height() * 0.5};
      const double midR =
        (RadialMenuWidget::InnerRadius + RadialMenuWidget::OuterRadius) * 0.5;
      const double angle = -Pi * 0.5 + static_cast<double>(idx) * (TwoPi / 4.0);
      return c + QPointF{std::cos(angle) * midR, std::sin(angle) * midR};
    };

    // Switch sectors and hover center disc while submenu is open
    bool closedAfterCenterHover = false;
    QTimer::singleShot(0, &menu, [&]() {
      menu.openSubmenuForTesting(2);
      REQUIRE(menu.activeSubmenu() != nullptr);
      REQUIRE(menu.activeSubmenuSector() == 2);

      // Hover sector 3 while sector 2's submenu is open
      const auto s3Global = QPointF{menu.mapToGlobal(sectorLocalPos(3).toPoint())};
      auto moveS3 = QMouseEvent{
        QEvent::MouseMove,
        QPointF{0.0, 0.0},
        s3Global,
        Qt::NoButton,
        Qt::NoButton,
        Qt::NoModifier};
      QApplication::sendEvent(menu.activeSubmenu(), &moveS3);

      // Switch submenu to sector 3
      menu.openSubmenuForTesting(3);
      REQUIRE(menu.activeSubmenu() != nullptr);
      REQUIRE(menu.activeSubmenuSector() == 3);

      // Move mouse into center cancel disc -> queued close of active submenu
      const auto centerGlobal =
        QPointF{menu.mapToGlobal(QPoint{menu.width() / 2, menu.height() / 2})};
      auto moveCenter = QMouseEvent{
        QEvent::MouseMove,
        QPointF{0.0, 0.0},
        centerGlobal,
        Qt::NoButton,
        Qt::NoButton,
        Qt::NoModifier};
      QApplication::sendEvent(menu.activeSubmenu(), &moveCenter);
      QApplication::processEvents();
      closedAfterCenterHover = (menu.activeSubmenu() == nullptr);
      menu.dismiss();
    });
    QTimer::singleShot(2000, &menu, &RadialMenuWidget::dismiss);
    menu.exec(QPoint{400, 400});
    QApplication::processEvents();
    CHECK(closedAfterCenterHover);
    CHECK(directFired == 0);
    CHECK(leafFired == 0);

    // Escape while submenu is open dismisses cleanly
    QTimer::singleShot(0, &menu, [&]() {
      menu.openSubmenuForTesting(2);
      REQUIRE(menu.activeSubmenu() != nullptr);
      auto escEvent = QKeyEvent{QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier};
      QApplication::sendEvent(menu.activeSubmenu(), &escEvent);
    });
    QTimer::singleShot(2000, &menu, &RadialMenuWidget::dismiss);
    menu.exec(QPoint{400, 400});
    QApplication::processEvents();
    CHECK(menu.activeSubmenu() == nullptr);
    CHECK(leafFired == 0);

    // Clicking outside wheel and submenu dismisses cleanly
    QTimer::singleShot(0, &menu, [&]() {
      menu.openSubmenuForTesting(2);
      REQUIRE(menu.activeSubmenu() != nullptr);
      const auto outsideGlobal = QPointF{menu.mapToGlobal(QPoint{-50, -50})};
      auto pressOutside = QMouseEvent{
        QEvent::MouseButtonPress,
        QPointF{-50.0, -50.0},
        outsideGlobal,
        Qt::LeftButton,
        Qt::LeftButton,
        Qt::NoModifier};
      QApplication::sendEvent(menu.activeSubmenu(), &pressOutside);
    });
    QTimer::singleShot(2000, &menu, &RadialMenuWidget::dismiss);
    menu.exec(QPoint{400, 400});
    QApplication::processEvents();
    CHECK(menu.activeSubmenu() == nullptr);
    CHECK(leafFired == 0);

    // Repeated open -> trigger submenu item -> close cycles
    for (int iter = 0; iter < 3; ++iter)
    {
      QTimer::singleShot(0, &menu, [&]() {
        menu.openSubmenuForTesting(2);
        auto* submenu = menu.activeSubmenu();
        REQUIRE(submenu != nullptr);
        REQUIRE(!submenu->actions().isEmpty());
        submenu->actions().first()->trigger();
      });
      QTimer::singleShot(2000, &menu, &RadialMenuWidget::dismiss);
      menu.exec(QPoint{400, 400});
      QApplication::processEvents();
      CHECK(leafFired == iter + 1);
      CHECK(menu.activeSubmenu() == nullptr);
    }
  }

  SECTION("re-entrant exec call returns immediately without blocking")
  {
    auto sectors = std::vector<RadialMenuSector>{};
    auto s0 = RadialMenuSector{};
    s0.label = QStringLiteral("Direct");
    sectors.push_back(std::move(s0));

    auto menu = RadialMenuWidget{std::move(sectors), nullptr};
    menu.setAttribute(Qt::WA_DontShowOnScreen, true);

    bool reentrantReturned = false;
    QTimer::singleShot(0, &menu, [&]() {
      menu.exec(QPoint{400, 400});
      reentrantReturned = true;
      menu.dismiss();
    });
    QTimer::singleShot(2000, &menu, &RadialMenuWidget::dismiss);
    menu.exec(QPoint{400, 400});
    QApplication::processEvents();

    CHECK(reentrantReturned);
  }

  SECTION("submenu stays open when returning to active sector or clicking it, and middle click is ignored")
  {
    int leafFired = 0;
    auto sectors = std::vector<RadialMenuSector>{};
    for (int i = 0; i < 4; ++i)
    {
      auto sector = RadialMenuSector{};
      sector.label = QString{"S%1"}.arg(i);
      if (i == 2)
      {
        auto act = RadialMenuAction{};
        act.label = QStringLiteral("Item 2");
        act.callback = [&]() { ++leafFired; };
        sector.items.push_back(std::move(act));
      }
      sectors.push_back(std::move(sector));
    }

    auto menu = RadialMenuWidget{std::move(sectors), nullptr};
    menu.setAttribute(Qt::WA_DontShowOnScreen, true);

    const auto sectorLocalPos = [&](const int idx) {
      const auto c = QPointF{menu.width() * 0.5, menu.height() * 0.5};
      const double midR =
        (RadialMenuWidget::InnerRadius + RadialMenuWidget::OuterRadius) * 0.5;
      const double angle = -Pi * 0.5 + static_cast<double>(idx) * (TwoPi / 4.0);
      return c + QPointF{std::cos(angle) * midR, std::sin(angle) * midR};
    };

    bool sameSubmenuAfterReenter = false;
    bool sameSubmenuAfterClick = false;
    bool stillVisibleAfterMiddleClick = false;

    QTimer::singleShot(0, &menu, [&]() {
      menu.openSubmenuForTesting(2);
      auto* originalSubmenu = menu.activeSubmenu();
      REQUIRE(originalSubmenu != nullptr);

      // Schedule a close by hovering center, then immediately return to sector 2
      const auto centerGlobal =
        QPointF{menu.mapToGlobal(QPoint{menu.width() / 2, menu.height() / 2})};
      auto moveCenter = QMouseEvent{
        QEvent::MouseMove,
        QPointF{0.0, 0.0},
        centerGlobal,
        Qt::NoButton,
        Qt::NoButton,
        Qt::NoModifier};
      QApplication::sendEvent(originalSubmenu, &moveCenter);

      const auto s2Local = sectorLocalPos(2);
      const auto s2Global = QPointF{menu.mapToGlobal(s2Local.toPoint())};
      auto moveBackS2 = QMouseEvent{
        QEvent::MouseMove,
        QPointF{0.0, 0.0},
        s2Global,
        Qt::NoButton,
        Qt::NoButton,
        Qt::NoModifier};
      QApplication::sendEvent(originalSubmenu, &moveBackS2);
      QApplication::processEvents();
      sameSubmenuAfterReenter = (menu.activeSubmenu() == originalSubmenu);

      // Clicking the already-open sector 2 keeps the same QMenu instance
      auto clickS2 = QMouseEvent{
        QEvent::MouseButtonPress,
        QPointF{0.0, 0.0},
        s2Global,
        Qt::LeftButton,
        Qt::LeftButton,
        Qt::NoModifier};
      QApplication::sendEvent(originalSubmenu, &clickS2);
      QApplication::processEvents();
      sameSubmenuAfterClick = (menu.activeSubmenu() == originalSubmenu);

      // Middle-button click outside does not dismiss
      const auto outsideGlobal = QPointF{menu.mapToGlobal(QPoint{-40, -40})};
      auto midClick = QMouseEvent{
        QEvent::MouseButtonPress,
        QPointF{-40.0, -40.0},
        outsideGlobal,
        Qt::MiddleButton,
        Qt::MiddleButton,
        Qt::NoModifier};
      QApplication::sendEvent(originalSubmenu, &midClick);
      QApplication::processEvents();
      stillVisibleAfterMiddleClick = menu.isVisible() && menu.activeSubmenu() != nullptr;

      menu.dismiss();
    });
    QTimer::singleShot(2000, &menu, &RadialMenuWidget::dismiss);
    menu.exec(QPoint{400, 400});
    QApplication::processEvents();

    CHECK(sameSubmenuAfterReenter);
    CHECK(sameSubmenuAfterClick);
    CHECK(stillVisibleAfterMiddleClick);
    CHECK(leafFired == 0);
  }
}

} // namespace tb::ui

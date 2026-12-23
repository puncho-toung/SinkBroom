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
#include <QColor>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPalette>
#include <QPixmap>
#include <QScreen>
#include <QTimer>
#include <QWheelEvent>

#include "prefs/Preferences.h"
#include "ui/CatchConfig.h"
#include "ui/RadialMenuConfig.h"
#include "ui/RadialMenuWidget.h"
#include "ui/ThemePalettes.h"

#include <cmath>
#include <string>
#include <unordered_set>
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

  SECTION("Maya-style upper arc and 6 o'clock Quick Access geometry, hit-testing, and clamping")
  {
    constexpr double UpperArcStartRad = 5.0 * Pi / 6.0;
    constexpr double UpperArcSpanRad = 4.0 * Pi / 3.0;
    const double lowestWedgeOffsetY = RadialMenuWidget::OuterRadius * std::sin(Pi / 6.0);

    for (size_t wedgeCount = MinRadialWedges; wedgeCount <= MaxRadialWedges; ++wedgeCount)
    {
      auto sectors = std::vector<RadialMenuSector>{};
      for (size_t i = 0u; i < wedgeCount; ++i)
      {
        auto s = RadialMenuSector{};
        s.label = QString{"Wedge %1"}.arg(i);
        sectors.push_back(std::move(s));
      }

      auto qa = std::vector<RadialMenuAction>{};
      for (int i = 0; i < 6; ++i)
      {
        auto act = RadialMenuAction{};
        act.label = i == 5 ? QStringLiteral("Save Selection as Prefab...")
                           : QString{"Quick %1"}.arg(i);
        qa.push_back(std::move(act));
      }

      auto menu = RadialMenuWidget{std::move(sectors), std::move(qa), nullptr};
      const auto wc = menu.wheelCenter();
      const auto qaRect = menu.quickAccessRect();
      REQUIRE_FALSE(qaRect.isNull());
      // Quick Access box must sit strictly below the lowest wedge vertices for ZERO overlap
      CHECK(qaRect.top() > wc.y() + lowestWedgeOffsetY);
      CHECK(qaRect.width() >= 210.0);
      CHECK(menu.height() >= static_cast<int>(std::ceil(qaRect.bottom())));

      // South 120° gap centered at 6 o'clock (+pi/2) returns -1 for sectorAt
      const double midR =
        (RadialMenuWidget::InnerRadius + RadialMenuWidget::OuterRadius) * 0.5;
      CHECK(menu.sectorAt(wc + QPointF{0.0, midR}) == -1);
      CHECK(
        menu.sectorAt(
          wc + QPointF{std::cos(Pi * 0.25) * midR, std::sin(Pi * 0.25) * midR})
        == -1);
      CHECK(
        menu.sectorAt(
          wc + QPointF{std::cos(Pi * 0.75) * midR, std::sin(Pi * 0.75) * midR})
        == -1);

      // All N wedges map cleanly across the 240° upper/side arc and never overlap qaRect
      const double step = UpperArcSpanRad / static_cast<double>(wedgeCount);
      for (size_t i = 0u; i < wedgeCount; ++i)
      {
        const double midAngle =
          UpperArcStartRad + (static_cast<double>(i) + 0.5) * step;
        const auto pt =
          wc + QPointF{std::cos(midAngle) * midR, std::sin(midAngle) * midR};
        const auto outerPt =
          wc + QPointF{
                 std::cos(midAngle) * RadialMenuWidget::OuterRadius,
                 std::sin(midAngle) * RadialMenuWidget::OuterRadius};
        CAPTURE(wedgeCount, i);
        CHECK(menu.sectorAt(pt) == static_cast<int>(i));
        CHECK_FALSE(qaRect.contains(pt));
        CHECK_FALSE(qaRect.contains(outerPt));
      }

      // Render smoke test (ensures paintEvent draws upper arc + Quick Access without issues)
      const auto pixmap = menu.grab();
      CHECK(!pixmap.isNull());
    }

    // clampedTopLeftForWheelCenter aligns wheelCenter on cursor and clamps tall widget
    const auto avail = QRect{0, 0, 1000, 700};
    const auto sz = QSize{316, 440};
    const auto offset = QPointF{158.0, 158.0};

    CHECK(
      RadialMenuWidget::clampedTopLeftForWheelCenter(
        QPoint{500, 300}, offset, sz, avail)
      == QPoint{342, 142});
    // Near bottom clamps entire widget inside avail
    CHECK(
      RadialMenuWidget::clampedTopLeftForWheelCenter(
        QPoint{500, 620}, offset, sz, avail)
      == QPoint{342, 260});
  }

  SECTION("Quick Access hover closes active submenu and click defers callback until after teardown")
  {
    int qa0Count = 0;
    int qaDisabledCount = 0;
    bool visibleDuringCallback = true;
    bool submenuActiveDuringCallback = true;
    RadialMenuWidget* menuPtr = nullptr;

    auto sectors = std::vector<RadialMenuSector>{};
    for (int i = 0; i < 6; ++i)
    {
      auto s = RadialMenuSector{};
      s.label = QString{"Sector %1"}.arg(i);
      if (i == 2)
      {
        auto item = RadialMenuAction{};
        item.label = QStringLiteral("Subitem");
        s.items.push_back(std::move(item));
      }
      sectors.push_back(std::move(s));
    }

    auto qa = std::vector<RadialMenuAction>{};
    {
      auto a0 = RadialMenuAction{};
      a0.label = QStringLiteral("Properties");
      a0.enabled = true;
      a0.checked = true;
      a0.callback = [&]() {
        ++qa0Count;
        if (menuPtr)
        {
          visibleDuringCallback = menuPtr->isVisible();
          submenuActiveDuringCallback = menuPtr->activeSubmenu() != nullptr;
        }
      };
      qa.push_back(std::move(a0));
    }
    qa.push_back(RadialMenuAction::separator());
    {
      auto a2 = RadialMenuAction{};
      a2.label = QStringLiteral("Disabled Action");
      a2.enabled = false;
      a2.callback = [&]() { ++qaDisabledCount; };
      qa.push_back(std::move(a2));
    }

    auto menu = RadialMenuWidget{std::move(sectors), std::move(qa), nullptr};
    menu.setAttribute(Qt::WA_DontShowOnScreen, true);
    menuPtr = &menu;

    const auto qaRect = menu.quickAccessRect();
    const auto row0Pos = QPointF{
      qaRect.center().x(),
      qaRect.top() + RadialMenuWidget::QuickAccessPanelPaddingY
        + RadialMenuWidget::QuickAccessRowHeight * 0.5};
    const auto sepPos = QPointF{
      qaRect.center().x(),
      qaRect.top() + RadialMenuWidget::QuickAccessPanelPaddingY
        + RadialMenuWidget::QuickAccessRowHeight
        + RadialMenuWidget::QuickAccessSeparatorHeight * 0.5};
    const auto row2Pos = QPointF{
      qaRect.center().x(),
      qaRect.top() + RadialMenuWidget::QuickAccessPanelPaddingY
        + RadialMenuWidget::QuickAccessRowHeight
        + RadialMenuWidget::QuickAccessSeparatorHeight
        + RadialMenuWidget::QuickAccessRowHeight * 0.5};

    CHECK(menu.quickAccessRowAt(row0Pos) == 0);
    CHECK(menu.quickAccessRowAt(sepPos) == -1);
    CHECK(menu.quickAccessRowAt(row2Pos) == 2);
    CHECK(menu.quickAccessRowAt(QPointF{0.0, 0.0}) == -1);

    CHECK_FALSE(menu.triggerQuickAccessForTesting(-1));
    CHECK_FALSE(menu.triggerQuickAccessForTesting(1)); // separator
    CHECK_FALSE(menu.triggerQuickAccessForTesting(2)); // disabled
    CHECK(qaDisabledCount == 0);

    bool submenuOpened1 = false;
    bool submenuOpened2 = false;
    bool submenuClosedOnQaHover = false;
    bool submenuClosedOnQaPaddingHover = false;
    int hoveredQaDuringHover = -1;
    int hoveredSectorDuringHover = 0;

    // Hovering a Quick Access row while a submenu is open clears sector hover & closes submenu,
    // then hovering Quick Access padding also closes submenu, then clicking row 0 runs callback
    // strictly after teardown.
    QTimer::singleShot(0, &menu, [&]() {
      menu.openSubmenuForTesting(2);
      submenuOpened1 = (menu.activeSubmenu() != nullptr);
      if (!submenuOpened1)
      {
        menu.dismiss();
        return;
      }

      const auto row0Global = QPointF{menu.mapToGlobal(row0Pos.toPoint())};
      auto hoverEv = QMouseEvent{
        QEvent::MouseMove,
        QPointF{0.0, 0.0},
        row0Global,
        Qt::NoButton,
        Qt::NoButton,
        Qt::NoModifier};
      QApplication::sendEvent(menu.activeSubmenu(), &hoverEv);
      hoveredQaDuringHover = menu.hoveredQuickAccessIndex();
      hoveredSectorDuringHover = menu.hoveredSector();
      QApplication::processEvents();
      submenuClosedOnQaHover = (menu.activeSubmenu() == nullptr);

      // Re-open submenu and hover Quick Access separator/padding (row == -1, sector == -1)
      menu.openSubmenuForTesting(2);
      if (menu.activeSubmenu() != nullptr)
      {
        const auto sepGlobal = QPointF{menu.mapToGlobal(sepPos.toPoint())};
        auto padHoverEv = QMouseEvent{
          QEvent::MouseMove,
          QPointF{0.0, 0.0},
          sepGlobal,
          Qt::NoButton,
          Qt::NoButton,
          Qt::NoModifier};
        QApplication::sendEvent(menu.activeSubmenu(), &padHoverEv);
        QApplication::processEvents();
        submenuClosedOnQaPaddingHover = (menu.activeSubmenu() == nullptr);
      }

      // Re-open submenu and click Quick Access row 0 directly through eventFilter
      menu.openSubmenuForTesting(2);
      submenuOpened2 = (menu.activeSubmenu() != nullptr);
      if (!submenuOpened2)
      {
        menu.dismiss();
        return;
      }
      auto clickEv = QMouseEvent{
        QEvent::MouseButtonPress,
        QPointF{0.0, 0.0},
        row0Global,
        Qt::LeftButton,
        Qt::LeftButton,
        Qt::NoModifier};
      QApplication::sendEvent(menu.activeSubmenu(), &clickEv);
    });
    QTimer::singleShot(2000, &menu, &RadialMenuWidget::dismiss);
    menu.exec(QPoint{400, 400});
    QApplication::processEvents();

    CHECK(submenuOpened1);
    CHECK(submenuOpened2);
    CHECK(hoveredQaDuringHover == 0);
    CHECK(hoveredSectorDuringHover == -1);
    CHECK(submenuClosedOnQaHover);
    CHECK(submenuClosedOnQaPaddingHover);
    CHECK(qa0Count == 1);
    CHECK_FALSE(visibleDuringCallback);
    CHECK_FALSE(submenuActiveDuringCallback);
    CHECK(menu.activeSubmenu() == nullptr);
  }

  SECTION("Quick Access height is capped and scrollable, and shifted open ignores unmoved click")
  {
    auto sectors = std::vector<RadialMenuSector>{};
    for (int i = 0; i < 6; ++i)
    {
      auto s = RadialMenuSector{};
      s.label = QString{"Sector %1"}.arg(i);
      sectors.push_back(std::move(s));
    }

    int firedCount = 0;
    auto qa = std::vector<RadialMenuAction>{};
    for (int i = 0; i < 22; ++i)
    {
      auto a = RadialMenuAction{};
      a.label = QString{"Action %1"}.arg(i);
      a.enabled = true;
      a.callback = [&]() { ++firedCount; };
      qa.push_back(std::move(a));
    }

    auto menu = RadialMenuWidget{std::move(sectors), std::move(qa), nullptr};
    menu.setAttribute(Qt::WA_DontShowOnScreen, true);

    CHECK(menu.height() <= 540);

    const auto qaRect = menu.quickAccessRect();
    const auto firstRowPos = QPointF{
      qaRect.center().x(),
      qaRect.top() + RadialMenuWidget::QuickAccessPanelPaddingY
        + RadialMenuWidget::QuickAccessRowHeight * 0.5};
    CHECK(menu.quickAccessRowAt(firstRowPos) == 0);

    auto wheelDown = QWheelEvent{
      firstRowPos,
      menu.mapToGlobal(firstRowPos.toPoint()),
      QPoint{},
      QPoint{0, -120},
      Qt::NoButton,
      Qt::NoModifier,
      Qt::NoScrollPhase,
      false};
    QApplication::sendEvent(&menu, &wheelDown);
    CHECK(menu.quickAccessScrollOffset() > 0.0);
    CHECK(menu.quickAccessRowAt(firstRowPos) > 0);

    // Open near bottom edge of available screen geometry so the menu is shifted up and
    // the original cursor position lands directly over Quick Access rows; an immediate
    // right-click without moving the pointer must dismiss without firing any callback.
    const auto* screen = QGuiApplication::primaryScreen();
    const auto avail = screen ? screen->availableGeometry() : QRect{0, 0, 1920, 1080};
    const auto nearBottom = QPoint{avail.center().x(), avail.bottom() - 20};

    QTimer::singleShot(0, &menu, [&]() {
      const auto localPos = QPointF{menu.mapFromGlobal(nearBottom)};
      auto rightClick = QMouseEvent{
        QEvent::MouseButtonPress,
        localPos,
        QPointF{nearBottom},
        Qt::RightButton,
        Qt::RightButton,
        Qt::NoModifier};
      QApplication::sendEvent(&menu, &rightClick);
    });
    QTimer::singleShot(2000, &menu, &RadialMenuWidget::dismiss);
    menu.exec(nearBottom);
    QApplication::processEvents();

    CHECK(firedCount == 0);
  }
}

TEST_CASE("RadialMenuConfig")
{
  SECTION("defaultRadialMenuConfig has 6 upper wedges (without properties) and 6 Quick Access actions")
  {
    const auto cfg = defaultRadialMenuConfig();
    CHECK(cfg.wedgeCount == 6u);
    CHECK(
      cfg.wedgeCategoryIds
      == std::vector<QString>{
        QStringLiteral("geometry"),
        QStringLiteral("brush_shape"),
        QStringLiteral("sculpt"),
        QStringLiteral("create"),
        QStringLiteral("groups"),
        QStringLiteral("surface"),
      });
    CHECK(
      cfg.quickAccessIds
      == std::vector<QString>{
        QStringLiteral("properties"),
        QStringLiteral("create_light"),
        QStringLiteral("create_sound"),
        QStringLiteral("group_objects"),
        QStringLiteral("ungroup_objects"),
        QStringLiteral("save_prefab"),
      });
  }

  SECTION("serialize and parse round-trip custom wedge counts 2..8 and Quick Access")
  {
    for (size_t count = MinRadialWedges; count <= MaxRadialWedges; ++count)
    {
      auto cfg = defaultRadialMenuConfig();
      cfg.wedgeCount = count;
      cfg = normalizeRadialMenuConfig(cfg);
      CHECK(cfg.wedgeCategoryIds.size() == count);

      const auto json = serializeRadialMenuConfig(cfg);
      const auto parsed = parseRadialMenuConfig(json);
      CHECK(parsed == cfg);
    }

    auto custom = RadialMenuConfigData{
      4u,
      {
        QStringLiteral("properties"),
        QStringLiteral("edit"),
        QStringLiteral("view"),
        QStringLiteral("surface"),
      },
      {
        QStringLiteral("duplicate"),
        QStringLiteral("center_camera"),
      },
    };
    const auto parsed = parseRadialMenuConfig(serializeRadialMenuConfig(custom));
    CHECK(parsed == custom);
  }

  SECTION("distinguishes explicit empty quickAccess array from missing key and recovers from corrupt JSON")
  {
    // Empty or malformed input falls back to defaults
    CHECK(parseRadialMenuConfig("") == defaultRadialMenuConfig());
    CHECK(parseRadialMenuConfig("{not valid json") == defaultRadialMenuConfig());
    CHECK(parseRadialMenuConfig("[]") == defaultRadialMenuConfig());

    // Explicit empty quickAccess array stays empty
    const auto emptyQa = parseRadialMenuConfig(
      R"({"wedgeCount":3,"wedges":["geometry","create","surface"],"quickAccess":[]})");
    CHECK(emptyQa.wedgeCount == 3u);
    CHECK(emptyQa.wedgeCategoryIds.size() == 3u);
    CHECK(emptyQa.quickAccessIds.empty());

    // Missing quickAccess key falls back to default quickAccess items
    const auto missingQa = parseRadialMenuConfig(
      R"({"wedgeCount":3,"wedges":["geometry","create","surface"]})");
    CHECK(missingQa.quickAccessIds == defaultRadialMenuConfig().quickAccessIds);

    // Out-of-range wedgeCount, unknown IDs, and duplicate quickAccess are normalized
    const auto clamped = parseRadialMenuConfig(
      R"({"wedgeCount":99,"wedges":["bogus_id","edit"],"quickAccess":["duplicate","bogus","duplicate","delete"]})");
    CHECK(clamped.wedgeCount == MaxRadialWedges);
    CHECK(clamped.wedgeCategoryIds.size() == MaxRadialWedges);
    for (const auto& id : clamped.wedgeCategoryIds)
    {
      CHECK(findRadialWedgeCategory(id).has_value());
    }
    CHECK(
      clamped.quickAccessIds
      == std::vector<QString>{QStringLiteral("duplicate"), QStringLiteral("delete")});

    // Duplicate wedge categories are deduplicated into distinct valid categories
    const auto dedupWedges = parseRadialMenuConfig(
      R"({"wedgeCount":3,"wedges":["create","create","surface"]})");
    REQUIRE(dedupWedges.wedgeCategoryIds.size() == 3u);
    CHECK(dedupWedges.wedgeCategoryIds[0] == QStringLiteral("create"));
    CHECK(dedupWedges.wedgeCategoryIds[2] == QStringLiteral("surface"));
    const auto uniqueSet = std::unordered_set<QString>{
      dedupWedges.wedgeCategoryIds.begin(), dedupWedges.wedgeCategoryIds.end()};
    CHECK(uniqueSet.size() == 3u);
  }

  SECTION("shifted edge-clamped popup suppresses hover until the pointer moves")
  {
    auto sectors = std::vector<RadialMenuSector>{};
    for (int i = 0; i < 4; ++i)
    {
      auto s = RadialMenuSector{};
      s.label = QString{"S%1"}.arg(i);
      s.callback = []() {};
      sectors.push_back(std::move(s));
    }

    auto menu = RadialMenuWidget{std::move(sectors), nullptr};
    menu.setAttribute(Qt::WA_DontShowOnScreen, true);

    int hoverOnOpen = 99;
    int hoverAfterSamePos = 99;
    int hoverAfterMove = -1;

    QTimer::singleShot(0, &menu, [&]() {
      hoverOnOpen = menu.hoveredSector();

      // Synthetic mouse move at the open cursor position (0, 0) must still not select a wedge
      const auto sameLocal = QPointF{menu.mapFromGlobal(QPoint{0, 0})};
      auto sameMove = QMouseEvent{
        QEvent::MouseMove,
        sameLocal,
        QPointF{0.0, 0.0},
        Qt::NoButton,
        Qt::NoButton,
        Qt::NoModifier};
      QApplication::sendEvent(&menu, &sameMove);
      hoverAfterSamePos = menu.hoveredSector();

      // Real movement onto sector 0 activates hover
      const auto c = menu.wheelCenter();
      const double midR =
        (RadialMenuWidget::InnerRadius + RadialMenuWidget::OuterRadius) * 0.5;
      const auto targetLocal = c + QPointF{0.0, -midR};
      const auto targetGlobal = QPointF{menu.mapToGlobal(targetLocal.toPoint())};
      auto realMove = QMouseEvent{
        QEvent::MouseMove,
        targetLocal,
        targetGlobal,
        Qt::NoButton,
        Qt::NoButton,
        Qt::NoModifier};
      QApplication::sendEvent(&menu, &realMove);
      hoverAfterMove = menu.hoveredSector();
      menu.dismiss();
    });
    QTimer::singleShot(2000, &menu, &RadialMenuWidget::dismiss);
    // Open at top-left screen edge (0, 0) so the popup must shift away from the cursor
    menu.exec(QPoint{0, 0});
    QApplication::processEvents();

    CHECK(hoverOnOpen == -1);
    CHECK(hoverAfterSamePos == -1);
    CHECK(hoverAfterMove >= 0);
  }

  SECTION("adapts painted wheel palette across Royal, Goldnight, Emeralis, Ossuary, and System themes")
  {
    CHECK(Preferences::RoyalTheme == "Royal");
    CHECK(Preferences::GoldnightTheme == "Goldnight");
    CHECK(Preferences::EmeralisTheme == "Emeralis");
    CHECK(Preferences::OssuaryTheme == "Ossuary");
    CHECK(Preferences::canonicalThemeName("Black & Gold") == "Royal");
    CHECK(Preferences::isCustomDarkTheme("Royal"));
    CHECK(Preferences::isCustomDarkTheme("Goldnight"));
    CHECK(Preferences::isCustomDarkTheme("Emeralis"));
    CHECK(Preferences::isCustomDarkTheme("Black & Gold"));
    CHECK_FALSE(Preferences::isCustomDarkTheme("Ossuary"));
    CHECK(Preferences::isCustomTheme("Royal"));
    CHECK(Preferences::isCustomTheme("Goldnight"));
    CHECK(Preferences::isCustomTheme("Emeralis"));
    CHECK(Preferences::isCustomTheme("Ossuary"));

    int directCount = 0;
    int disabledCount = 0;
    auto widget =
      RadialMenuWidget{makeSevenTestSectors(directCount, disabledCount), nullptr};

    const auto sampleSectorPixel = [&](const QPalette& palette) {
      widget.setPalette(palette);
      auto image = QImage{widget.size(), QImage::Format_ARGB32_Premultiplied};
      image.fill(Qt::transparent);
      widget.render(&image);

      // Sample midpoint of sector 0 (12 o'clock, clear of center text)
      const auto c = widget.wheelCenter();
      const double sampleR = RadialMenuWidget::InnerRadius + 14.0;
      const auto pt =
        QPoint{static_cast<int>(std::lround(c.x())), static_cast<int>(std::lround(c.y() - sampleR))};
      return image.pixelColor(pt);
    };

    // Royal crimson-black + antique gold palette
    const auto royalPal = paletteForTheme(Preferences::RoyalTheme);
    const auto royalColor = sampleSectorPixel(royalPal);
    CHECK(royalColor.alpha() > 180);
    CHECK(royalColor.red() > royalColor.green());
    CHECK(royalColor.red() > royalColor.blue());

    // Goldnight pure neutral black (R == G == B) + pale gold palette
    const auto goldnightPal = paletteForTheme(Preferences::GoldnightTheme);
    const auto goldnightColor = sampleSectorPixel(goldnightPal);
    CHECK(goldnightColor.alpha() > 180);
    CHECK(goldnightColor.red() == goldnightColor.green());
    CHECK(goldnightColor.green() == goldnightColor.blue());

    // Emeralis deep obsidian-emerald + chartreuse highlight palette
    const auto emeralisPal = paletteForTheme(Preferences::EmeralisTheme);
    const auto emeralisColor = sampleSectorPixel(emeralisPal);
    CHECK(emeralisColor.alpha() > 180);
    CHECK(emeralisColor.green() > emeralisColor.red());
    CHECK(emeralisColor.green() > emeralisColor.blue());

    // Ossuary inverted dirty off-white bone (light-dominant) + dried crimson highlight
    const auto ossuaryPal = paletteForTheme(Preferences::OssuaryTheme);
    CHECK(ossuaryPal.color(QPalette::Window).lightness() >= 128);
    const auto ossuaryHighlight = ossuaryPal.color(QPalette::Highlight);
    CHECK(ossuaryHighlight.red() > ossuaryHighlight.green());
    CHECK(ossuaryHighlight.red() > ossuaryHighlight.blue());
    const auto ossuaryColor = sampleSectorPixel(ossuaryPal);
    CHECK(ossuaryColor.alpha() > 180);
    CHECK(ossuaryColor.lightness() > 150);
    CHECK(ossuaryColor.red() > ossuaryColor.blue());

    // System light palette -> cool dark-slate overlay
    auto lightPalette = QPalette{QColor{240, 240, 240}};
    lightPalette.setColor(QPalette::Window, QColor{240, 240, 240});
    lightPalette.setColor(QPalette::WindowText, QColor{20, 20, 20});
    lightPalette.setColor(QPalette::Highlight, QColor{255, 185, 0}); // low-contrast yellow accent
    lightPalette.setColor(QPalette::HighlightedText, QColor{255, 255, 255});

    const auto lightColor = sampleSectorPixel(lightPalette);
    CHECK(lightColor.alpha() > 180);
    CHECK(lightColor.blue() > lightColor.red());
  }
}

} // namespace tb::ui

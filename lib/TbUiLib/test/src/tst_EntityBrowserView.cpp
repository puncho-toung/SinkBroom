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

#include <QPushButton>
#include <QScrollBar>

#include "SidebarTestUtils.h"
#include "base/PreferenceManager.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "prefs/Preferences.h"
#include "ui/CatchConfig.h"
#include "ui/CellLayout.h"
#include "ui/EntityBrowser.h"
#include "ui/EntityBrowserView.h"
#include "ui/MapDocument.h"

#include <any>
#include <filesystem>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

TEST_CASE("EntityBrowserView")
{
  SECTION("entityGroupOpen")
  {
    // Empty search: open iff opened by hand
    CHECK_FALSE(entityGroupOpen(false, false, false));
    CHECK_FALSE(entityGroupOpen(false, false, true));
    CHECK(entityGroupOpen(false, true, false));
    CHECK(entityGroupOpen(false, true, true));

    // Active search: open unless closed during this search
    CHECK(entityGroupOpen(true, false, false));
    CHECK_FALSE(entityGroupOpen(true, false, true));
    CHECK(entityGroupOpen(true, true, false));
    CHECK_FALSE(entityGroupOpen(true, true, true));
  }

  SECTION("CellLayout handles closed groups without rows")
  {
    auto layout = CellLayout{};
    layout.setOuterMargin(5.0f);
    layout.setGroupMargin(5.0f);
    layout.setRowMargin(10.0f);
    layout.setCellMargin(5.0f);
    layout.setCellWidth(64.0f, 64.0f);
    layout.setCellHeight(64.0f, 64.0f);
    layout.setWidth(200.0f);

    layout.addGroup("[+] ClosedA (3)", 15.0f);
    layout.addGroup("[+] ClosedB (2)", 15.0f);
    layout.addGroup("[-] OpenC (1)", 15.0f);
    layout.addItem(std::any{1}, "item", 64.0f, 64.0f, 40.0f, 12.0f);

    REQUIRE(layout.groups().size() == 3u);

    // Closed groups have exactly their heading height (no extra rowMargin)
    const auto& groupA = layout.groups()[0];
    const auto& groupB = layout.groups()[1];
    const auto& groupC = layout.groups()[2];

    CHECK(groupA.rows().empty());
    CHECK(groupA.bounds().top() == 0.0f);
    CHECK(groupA.bounds().height == 15.0f);

    CHECK(groupB.rows().empty());
    CHECK(groupB.bounds().top() == 20.0f); // 15 + groupMargin(5)
    CHECK(groupB.bounds().height == 15.0f);

    // Open group keeps title + rowMargin + row height unchanged
    REQUIRE(groupC.rows().size() == 1u);
    CHECK(groupC.bounds().top() == 40.0f); // 35 + groupMargin(5)
    CHECK(
      groupC.bounds().height
      == 15.0f + 10.0f + groupC.rows().front().bounds().height);

    // Closed group headings do not stick over following groups when scrolled partway off
    const auto scrolledA = layout.titleBoundsForVisibleRect(groupA, 8.0f, 100.0f);
    CHECK(scrolledA.top() == groupA.titleBounds().top());

    // Open group heading still sticks to the top while its rows remain visible
    const auto scrolledC = layout.titleBoundsForVisibleRect(groupC, 50.0f, 100.0f);
    CHECK(scrolledC.top() == 50.0f);

    // cellAt returns null on closed groups and finds the cell in the open group
    CHECK(layout.cellAt(20.0f, 5.0f) == nullptr);
    CHECK(layout.cellAt(20.0f, 25.0f) == nullptr);
    const auto& cellBounds = groupC.rows().front().cells().front().cellBounds();
    CHECK(
      layout.cellAt(cellBounds.left() + 1.0f, cellBounds.top() + 1.0f)
      == &groupC.rows().front().cells().front());

    // rowPosition steps one closed heading or item row at a time in both directions
    CHECK(layout.rowPosition(0.0f, 1) == groupB.titleBounds().top());
    CHECK(
      layout.rowPosition(groupB.titleBounds().top(), 1)
      == groupC.rows().front().bounds().top());
    CHECK(
      layout.rowPosition(groupC.rows().front().bounds().top(), -1)
      == groupB.titleBounds().top());
    CHECK(layout.rowPosition(groupB.titleBounds().top(), -1) == groupA.titleBounds().top());
    CHECK(layout.rowPosition(groupA.titleBounds().top(), -1) == groupA.titleBounds().top());

    // Resizing / re-validating preserves closed groups
    layout.setWidth(240.0f);
    REQUIRE(layout.groups().size() == 3u);
    CHECK(layout.groups()[0].title() == "[+] ClosedA (3)");
    CHECK(layout.groups()[0].bounds().height == 15.0f);
    CHECK(layout.groups()[1].title() == "[+] ClosedB (2)");
    CHECK(layout.groups()[1].bounds().height == 15.0f);
    CHECK(layout.groups()[2].rows().size() == 1u);
  }

  SECTION("CellLayout rowPosition steps across closed groups")
  {
    auto allClosed = CellLayout{};
    allClosed.setOuterMargin(5.0f);
    allClosed.setGroupMargin(5.0f);
    allClosed.setRowMargin(20.0f); // larger than heading height to verify no skip at y=0
    allClosed.setCellMargin(5.0f);
    allClosed.setCellWidth(64.0f, 64.0f);
    allClosed.setCellHeight(64.0f, 64.0f);
    allClosed.setWidth(200.0f);

    allClosed.addGroup("[+] A (2)", 15.0f);
    allClosed.addGroup("[+] B (3)", 15.0f);
    allClosed.addGroup("[+] C (1)", 15.0f);

    REQUIRE(allClosed.groups().size() == 3u);
    const auto topA = allClosed.groups()[0].titleBounds().top();
    const auto topB = allClosed.groups()[1].titleBounds().top();
    const auto topC = allClosed.groups()[2].titleBounds().top();

    CHECK(allClosed.rowPosition(topA, 1) == topB);
    CHECK(allClosed.rowPosition(topB, 1) == topC);
    CHECK(allClosed.rowPosition(topC, 1) == topC);
    CHECK(allClosed.rowPosition(topA, 2) == topC);

    CHECK(allClosed.rowPosition(topC, -1) == topB);
    CHECK(allClosed.rowPosition(topB, -1) == topA);
    CHECK(allClosed.rowPosition(topA, -1) == topA);
    CHECK(allClosed.rowPosition(topC, -2) == topA);

    // Open group followed by closed groups steps down into closed headings below it
    auto openThenClosed = CellLayout{};
    openThenClosed.setOuterMargin(5.0f);
    openThenClosed.setGroupMargin(5.0f);
    openThenClosed.setRowMargin(10.0f);
    openThenClosed.setCellMargin(5.0f);
    openThenClosed.setCellWidth(64.0f, 64.0f);
    openThenClosed.setCellHeight(64.0f, 64.0f);
    openThenClosed.setWidth(200.0f);

    openThenClosed.addGroup("[-] OpenA (1)", 15.0f);
    openThenClosed.addItem(std::any{1}, "item", 64.0f, 64.0f, 40.0f, 12.0f);
    openThenClosed.addGroup("[+] ClosedB (2)", 15.0f);
    openThenClosed.addGroup("[+] ClosedC (3)", 15.0f);

    REQUIRE(openThenClosed.groups().size() == 3u);
    const auto openRowTop = openThenClosed.groups()[0].rows().front().bounds().top();
    const auto closedBTop = openThenClosed.groups()[1].titleBounds().top();
    const auto closedCTop = openThenClosed.groups()[2].titleBounds().top();

    CHECK(openThenClosed.rowPosition(openRowTop, 1) == closedBTop);
    CHECK(openThenClosed.rowPosition(closedBTop, 1) == closedCTop);
    CHECK(openThenClosed.rowPosition(closedCTop, 1) == closedCTop);

    // Closed groups between two open groups are stepped through in both directions
    auto openClosedOpen = CellLayout{};
    openClosedOpen.setOuterMargin(5.0f);
    openClosedOpen.setGroupMargin(5.0f);
    openClosedOpen.setRowMargin(10.0f);
    openClosedOpen.setCellMargin(5.0f);
    openClosedOpen.setCellWidth(64.0f, 64.0f);
    openClosedOpen.setCellHeight(64.0f, 64.0f);
    openClosedOpen.setWidth(200.0f);

    openClosedOpen.addGroup("[-] OpenA (1)", 15.0f);
    openClosedOpen.addItem(std::any{1}, "itemA", 64.0f, 64.0f, 40.0f, 12.0f);
    openClosedOpen.addGroup("[+] ClosedB (2)", 15.0f);
    openClosedOpen.addGroup("[+] ClosedC (3)", 15.0f);
    openClosedOpen.addGroup("[-] OpenD (1)", 15.0f);
    openClosedOpen.addItem(std::any{2}, "itemD", 64.0f, 64.0f, 40.0f, 12.0f);

    REQUIRE(openClosedOpen.groups().size() == 4u);
    const auto rowATop = openClosedOpen.groups()[0].rows().front().bounds().top();
    const auto headBTop = openClosedOpen.groups()[1].titleBounds().top();
    const auto headCTop = openClosedOpen.groups()[2].titleBounds().top();
    const auto rowDTop = openClosedOpen.groups()[3].rows().front().bounds().top();

    CHECK(openClosedOpen.rowPosition(rowATop, 1) == headBTop);
    CHECK(openClosedOpen.rowPosition(headBTop, 1) == headCTop);
    CHECK(openClosedOpen.rowPosition(headCTop, 1) == rowDTop);
    CHECK(openClosedOpen.rowPosition(rowDTop, -1) == headCTop);
    CHECK(openClosedOpen.rowPosition(headCTop, -1) == headBTop);
    CHECK(openClosedOpen.rowPosition(headBTop, -1) == rowATop);
  }

  SECTION("EntityBrowser starts with Group enabled")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();
    auto browser = EntityBrowser{context.appController, context.document};

    QPushButton* groupButton = nullptr;
    for (auto* button : browser.findChildren<QPushButton*>())
    {
      if (button->text() == "Group")
      {
        groupButton = button;
        break;
      }
    }
    REQUIRE(groupButton != nullptr);
    CHECK(groupButton->isCheckable());
    CHECK(groupButton->isChecked());
  }
}

} // namespace tb::ui

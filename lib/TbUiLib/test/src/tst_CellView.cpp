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

#include <QApplication>
#include <QMouseEvent>

#include "SidebarTestUtils.h"
#include "gl/AttrString.h"
#include "ui/CatchConfig.h"
#include "ui/CellView.h"

#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

gl::AttrString centred(const std::vector<std::string>& lines)
{
  auto result = gl::AttrString{};
  for (const auto& line : lines)
  {
    result.appendCentered(line);
  }
  return result;
}

} // namespace

TEST_CASE("CellView")
{
  SECTION("cellTitleString")
  {
    // a one-line title, which is what every cell had before, is one centred line
    CHECK(cellTitleString("caulk") == centred({"caulk"}));
    CHECK(cellTitleString("caulk") != gl::AttrString{"caulk"});

    // one centred line per line, in order
    CHECK(
      cellTitleString("caulk\nSeals the map.") == centred({"caulk", "Seals the map."}));
    CHECK(
      cellTitleString("visportal\nArea portal: seals the\nboundary")
      == centred({"visportal", "Area portal: seals the", "boundary"}));

    // empty lines count, as the layout's measure counts them
    CHECK(cellTitleString("a\n\nb") == centred({"a", "", "b"}));
    CHECK(cellTitleString("a\n") == centred({"a", ""}));

    // an empty title has no lines
    CHECK(cellTitleString("") == gl::AttrString{});
  }

  SECTION("[M7f] double-click suppresses trailing release click without breaking subsequent clicks")
  {
    struct CountingCellView : public CellView
    {
      int clicks = 0;
      int doubleClicks = 0;

      explicit CountingCellView(AppController& appController)
        : CellView{appController}
      {
      }

      void doInitLayout(Layout&) override {}
      void doReloadLayout(Layout&) override {}
      void doRender(gl::Gl&, Layout&, float, float) override {}
      bool shouldRenderFocusIndicator() const override { return false; }
      void doLeftClick(Layout&, float, float) override { ++clicks; }
      void doLeftDoubleClick(Layout&, float, float) override { ++doubleClicks; }
    };

    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();
    auto view = CountingCellView{context.appController};
    view.resize(200, 200);

    auto sendMouse = [&](const QEvent::Type type, const QPointF& pos) {
      QMouseEvent ev{type, pos, pos, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
      switch (type)
      {
      case QEvent::MouseButtonPress:
        view.mousePressEvent(&ev);
        break;
      case QEvent::MouseButtonRelease:
        view.mouseReleaseEvent(&ev);
        break;
      case QEvent::MouseButtonDblClick:
        view.mouseDoubleClickEvent(&ev);
        break;
      default:
        break;
      }
    };

    const auto pt = QPointF{50.0, 50.0};
    // 1. Single click: Press -> Release => 1 click, 0 double-clicks
    sendMouse(QEvent::MouseButtonPress, pt);
    sendMouse(QEvent::MouseButtonRelease, pt);
    CHECK(view.clicks == 1);
    CHECK(view.doubleClicks == 0);

    // 2. Double-click sequence: Press -> Release -> DblClick -> Release
    //    Should increment clicks by 1 (first click) and doubleClicks by 1, NOT fire a trailing click!
    sendMouse(QEvent::MouseButtonPress, pt);
    sendMouse(QEvent::MouseButtonRelease, pt);
    sendMouse(QEvent::MouseButtonDblClick, pt);
    sendMouse(QEvent::MouseButtonRelease, pt);
    CHECK(view.clicks == 2);
    CHECK(view.doubleClicks == 1);

    // 3. Subsequent single click still works normally
    sendMouse(QEvent::MouseButtonPress, pt);
    sendMouse(QEvent::MouseButtonRelease, pt);
    CHECK(view.clicks == 3);
    CHECK(view.doubleClicks == 1);

    // 4. [F3-H1] Press + mouse jitter >= startDragDistance + Release with dndEnabled()==false
    //    must NOT swallow the click
    const auto movedPt = QPointF{pt.x() + QApplication::startDragDistance() + 5.0, pt.y()};
    sendMouse(QEvent::MouseButtonPress, pt);
    QMouseEvent moveEv{
      QEvent::MouseMove, movedPt, movedPt, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    view.mouseMoveEvent(&moveEv);
    sendMouse(QEvent::MouseButtonRelease, movedPt);
    CHECK(view.clicks == 4);
  }
}

} // namespace tb::ui

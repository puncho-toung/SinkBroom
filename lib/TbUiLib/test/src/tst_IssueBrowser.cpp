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

#include <QCheckBox>
#include <QCoreApplication>
#include <QTableView>
#include <QTest>

#include "SidebarTestUtils.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/WorldNode.h"
#include "ui/CatchConfig.h"
#include "ui/FlagsPopupEditor.h"
#include "ui/IssueBrowser.h"
#include "ui/MapDocument.h"

#include <algorithm>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

TEST_CASE("IssueBrowser")
{
  auto fixture = SidebarContextFixture{};
  auto panel = IssueBrowser{fixture.document()};

  SECTION("panelId")
  {
    // keys the dock's place in the saved window state
    CHECK(panel.panelId() == "Issues");
    CHECK(panel.panelId() == IssueBrowser::PanelId);
  }

  SECTION("title")
  {
    CHECK(panel.title() == "Issues");
  }

  SECTION("iconPath")
  {
    CHECK(panel.iconPath() == "Issues.svg");
    checkGreyscaleIcon(panel.iconPath());
  }

  SECTION("shownByDefault")
  {
    CHECK(panel.shownByDefault());
  }

  SECTION("defaultArea")
  {
    // where the info panel was, under the map views
    CHECK(panel.defaultArea() == Qt::BottomDockWidgetArea);
  }

  SECTION("minimumHeight")
  {
    // as tall as the info panel that held the page
    CHECK(panel.minimumHeight() == 100);
  }

  SECTION("the controls that sat in the info panel's tab bar are in the panel")
  {
    const auto checkBoxes = panel.findChildren<QCheckBox*>();
    CHECK(std::ranges::any_of(checkBoxes, [](const auto* checkBox) {
      return checkBox->text() == "Show hidden issues";
    }));
    CHECK(panel.findChild<FlagsPopupEditor*>() != nullptr);
  }

  SECTION("editing a child brush beneath an entity with issues and reloading does not dangle")
  {
    auto& document = fixture.document();
    auto& map = document.map();
    const auto builder = mdl::BrushBuilder{
      map.worldNode().mapFormat(),
      map.worldBounds(),
      map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
      map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

    // Brush entity with unknown/invalid classname generates an entity-level issue
    auto* brushEntity =
      new mdl::EntityNode{mdl::Entity{{{"classname", "nonexistent_entity_class"}}}};
    auto bRes = builder.createCuboid(vm::bbox3d{{0, 0, 0}, {32, 32, 32}}, "brick");
    REQUIRE(bRes.is_success());
    auto* childBrush = new mdl::BrushNode{std::move(bRes).value()};
    brushEntity->addChild(childBrush);

    auto* tableView = panel.findChild<QTableView*>();
    REQUIRE(tableView != nullptr);
    REQUIRE(tableView->model() != nullptr);

    REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushEntity}}}).empty());
    REQUIRE(QTest::qWaitFor([&]() { return tableView->model()->rowCount() > 0; }, 3000));

    // Mutate child brush beneath brushEntity (triggers ancestor invalidateIssues on brushEntity)
    mdl::selectNodes(map, {childBrush});
    REQUIRE(mdl::translateSelection(map, {16.0, 0.0, 0.0}));
    QCoreApplication::processEvents();

    // Toggling filter forces refreshDisplayedRows() immediately while ancestors were invalidated
    auto* checkBox = panel.findChild<QCheckBox*>();
    REQUIRE(checkBox != nullptr);
    checkBox->setChecked(true);
    QCoreApplication::processEvents();

    // Wait for incremental re-validation to complete without dangling issues
    REQUIRE(QTest::qWaitFor([&]() { return tableView->model()->rowCount() > 0; }, 3000));

    // Reload document cleanly (exercises documentWasLoadedNotifier order & reload())
    REQUIRE(document.create(
      document.map().environmentConfig(),
      mdl::DefaultGameInfo,
      mdl::MapFormat::Standard,
      vm::bbox3d{8192.0}));
    QCoreApplication::processEvents();
    CHECK(tableView->model()->rowCount() == 0);
  }
}

} // namespace tb::ui

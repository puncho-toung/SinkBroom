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

#include <QAbstractItemModel>
#include <QApplication>
#include <QGuiApplication>
#include <QScreen>
#include <QStringList>
#include <QWidget>

#include "SidebarTestUtils.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "ui/CatchConfig.h"
#include "ui/EntityBrowser.h"
#include "ui/EntityInspector.h"
#include "ui/EntityPropertiesDialog.h"
#include "ui/EntityPropertyModel.h"
#include "ui/EntityPropertyTable.h"
#include "ui/MapDocument.h"
#include "ui/RenderView.h"

#include <algorithm>
#include <cmath>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

QStringList propertyKeys(const EntityPropertyTable& table)
{
  const auto* model = table.model();
  auto keys = QStringList{};
  for (int row = 0; row < model->rowCount(); ++row)
  {
    keys.push_back(model->index(row, EntityPropertyModel::ColumnKey).data().toString());
  }
  return keys;
}

void selectOnly(mdl::Map& map, mdl::Node* node)
{
  mdl::deselectAll(map);
  mdl::selectNodes(map, {node});
  QApplication::processEvents();
}

} // namespace

TEST_CASE("EntityInspector")
{
  auto fixture = SidebarContextFixture{};
  const auto context = fixture.context();
  auto panel = EntityInspector{context.appController, context.document};

  SECTION("panelId")
  {
    // keys the dock's place in the saved window state
    CHECK(panel.panelId() == "EntityInspector");
    CHECK(panel.panelId() == EntityInspector::PanelId);
  }

  SECTION("title")
  {
    CHECK(panel.title() == "Entity Palette");
  }

  SECTION("iconPath")
  {
    CHECK(panel.iconPath() == "EntityInspector.svg");
    checkGreyscaleIcon(panel.iconPath());
  }

  SECTION("shownByDefault")
  {
    CHECK(panel.shownByDefault());
  }

  SECTION("minimumWidth")
  {
    // as wide as the inspector that held the page
    CHECK(panel.minimumWidth() == 350);
  }

  SECTION("hosts EntityBrowser only, separated from EntityPropertyTable")
  {
    CHECK(panel.findChild<EntityBrowser*>() != nullptr);
    CHECK(panel.findChild<EntityPropertyTable*>() == nullptr);
  }
}

TEST_CASE("EntityPropertiesDialog")
{
  auto fixture = SidebarContextFixture{};
  const auto context = fixture.context();
  auto& map = context.document.map();

  auto* firstNode =
    new mdl::EntityNode{mdl::Entity{{{"classname", "first"}, {"first_key", "1"}}}};
  auto* secondNode =
    new mdl::EntityNode{mdl::Entity{{{"classname", "second"}, {"second_key", "2"}}}};
  REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {firstNode, secondNode}}})
             .empty());

  SECTION("the property table is not rebuilt while the floating window is hidden")
  {
    auto dialog = EntityPropertiesDialog{context.document};
    dialog.setAttribute(Qt::WA_DontShowOnScreen);

    const auto* table = dialog.findChild<EntityPropertyTable*>();
    REQUIRE(table != nullptr);

    // Selecting while the newly constructed dialog has never been shown defers rebuild
    selectOnly(map, firstNode);
    CHECK(!propertyKeys(*table).contains("first_key"));

    dialog.show();
    QApplication::processEvents();
    CHECK(propertyKeys(*table).contains("first_key"));

    // Hidden again: selection change defers rebuild until shown
    dialog.hide();
    selectOnly(map, secondNode);
    CHECK(propertyKeys(*table).contains("first_key"));
    CHECK(!propertyKeys(*table).contains("second_key"));

    dialog.show();
    QApplication::processEvents();
    CHECK(!propertyKeys(*table).contains("first_key"));
    CHECK(propertyKeys(*table).contains("second_key"));
  }

  SECTION("openForViewport expands to 75% of the viewport size and updates title")
  {
    selectOnly(map, secondNode);

    auto dummyViewport = QWidget{};
    dummyViewport.setAttribute(Qt::WA_DontShowOnScreen);
    dummyViewport.resize(1200, 800);

    auto dialog = EntityPropertiesDialog{context.document};
    dialog.setAttribute(Qt::WA_DontShowOnScreen);
    dialog.openForViewport(&dummyViewport);
    QApplication::processEvents();

    const auto* screen = dummyViewport.screen() ? dummyViewport.screen()
                                                : QGuiApplication::primaryScreen();
    const auto avail = screen ? screen->availableGeometry() : QRect{0, 0, 1920, 1080};
    const auto expectedW = std::clamp(
      static_cast<int>(std::lround(1200.0 * 0.75)),
      dialog.minimumWidth(),
      std::max(dialog.minimumWidth(), static_cast<int>(avail.width() * 0.9)));
    const auto expectedH = std::clamp(
      static_cast<int>(std::lround(800.0 * 0.75)),
      dialog.minimumHeight(),
      std::max(dialog.minimumHeight(), static_cast<int>(avail.height() * 0.9)));

    CHECK(!dialog.isHidden());
    CHECK(dialog.width() == expectedW);
    CHECK(dialog.height() == expectedH);
    CHECK(dialog.windowTitle().contains("second"));
  }
}

} // namespace tb::ui

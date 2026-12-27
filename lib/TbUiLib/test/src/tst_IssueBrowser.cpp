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
#include <QComboBox>
#include <QCoreApplication>
#include <QTableView>
#include <QTest>

#include "SidebarTestUtils.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/Issue.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/Validator.h"
#include "mdl/WorldNode.h"
#include "ui/CatchConfig.h"
#include "ui/FlagsPopupEditor.h"
#include "ui/IssueBrowser.h"
#include "ui/MapDocument.h"
#include "ui/ProblemCategories.h"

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

  SECTION("category dropdown exists and starts at All Issues (0)")
  {
    auto* categoryCombo = panel.findChild<QComboBox*>("IssueBrowser_CategoryCombo");
    REQUIRE(categoryCombo != nullptr);
    CHECK(panel.selectedCategory() == IssueFilter::AllIssues);
    CHECK(categoryCombo->currentText() == "All Issues (0)");
  }

  SECTION("category dropdown filters issues and tracks live counts across categories")
  {
    auto& document = fixture.document();
    auto& map = document.map();
    const auto builder = mdl::BrushBuilder{
      map.worldNode().mapFormat(),
      map.worldBounds(),
      map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
      map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

    // Entity with unknown classname (Entities & Definitions) and empty property value
    // (Properties & Links). DefaultGameInfo also has no definition for worldspawn
    // (a second Entities & Definitions issue).
    auto* entity = new mdl::EntityNode{mdl::Entity{{
      {"classname", "nonexistent_entity_class"},
      {"empty_prop", ""},
    }}};

    // Brush with non-integer vertices (Geometry & UV)
    auto brushResult =
      builder.createCuboid(vm::bbox3d{{0.5, 0.0, 0.0}, {32.5, 32.0, 32.0}}, "brick");
    REQUIRE(brushResult.is_success());
    auto* nonIntegerBrush = new mdl::BrushNode{std::move(brushResult).value()};

    // Empty group (Groups)
    auto* emptyGroup = new mdl::GroupNode{mdl::Group{"EmptyGroup"}};

    auto* categoryCombo = panel.findChild<QComboBox*>("IssueBrowser_CategoryCombo");
    auto* tableView = panel.findChild<QTableView*>();
    const auto checkBoxes = panel.findChildren<QCheckBox*>();
    const auto showHiddenIt = std::ranges::find_if(checkBoxes, [](const auto* checkBox) {
      return checkBox->text() == "Show hidden issues";
    });
    REQUIRE(categoryCombo != nullptr);
    REQUIRE(tableView != nullptr);
    REQUIRE(tableView->model() != nullptr);
    REQUIRE(showHiddenIt != checkBoxes.end());
    auto* showHiddenCheckBox = *showHiddenIt;

    const auto findComboIndexForFilter = [&](const IssueFilter filter) {
      return categoryCombo->findData(static_cast<int>(filter), Qt::UserRole);
    };

    const auto itemTextForFilter = [&](const IssueFilter filter) {
      const auto index = findComboIndexForFilter(filter);
      REQUIRE(index >= 0);
      return categoryCombo->itemText(index);
    };

    const auto selectFilterInCombo = [&](const IssueFilter filter) {
      const auto index = findComboIndexForFilter(filter);
      REQUIRE(index >= 0);
      categoryCombo->setCurrentIndex(index);
      QCoreApplication::processEvents();
    };

    REQUIRE(!mdl::addNodes(
               map, {{&mdl::parentForNodes(map), {entity, nonIntegerBrush, emptyGroup}}})
               .empty());
    REQUIRE(QTest::qWaitFor([&]() { return tableView->model()->rowCount() == 5; }, 3000));

    CHECK(itemTextForFilter(IssueFilter::AllIssues) == "All Issues (5)");
    CHECK(
      itemTextForFilter(IssueFilter::EntitiesAndDefinitions)
      == "Entities & Definitions (2)");
    CHECK(itemTextForFilter(IssueFilter::PropertiesAndLinks) == "Properties & Links (1)");
    CHECK(itemTextForFilter(IssueFilter::GeometryAndUv) == "Geometry & UV (1)");
    CHECK(itemTextForFilter(IssueFilter::MapBoundsAndPaths) == "Map Bounds & Paths (0)");
    CHECK(itemTextForFilter(IssueFilter::Groups) == "Groups (1)");
    CHECK(itemTextForFilter(IssueFilter::Other) == "Other (0)");

    // Filter to Entities & Definitions
    selectFilterInCombo(IssueFilter::EntitiesAndDefinitions);
    CHECK(panel.selectedCategory() == IssueFilter::EntitiesAndDefinitions);
    REQUIRE(tableView->model()->rowCount() == 2);
    for (int row = 0; row < tableView->model()->rowCount(); ++row)
    {
      const auto description =
        tableView->model()->data(tableView->model()->index(row, 1)).toString();
      CHECK(description.contains("not found in entity definitions"));
    }

    // Filter to Geometry & UV
    selectFilterInCombo(IssueFilter::GeometryAndUv);
    CHECK(panel.selectedCategory() == IssueFilter::GeometryAndUv);
    REQUIRE(tableView->model()->rowCount() == 1);
    CHECK(tableView->model()
            ->data(tableView->model()->index(0, 1))
            .toString()
            .contains("non-integer vertices"));

    // Filter to an empty category
    selectFilterInCombo(IssueFilter::MapBoundsAndPaths);
    CHECK(panel.selectedCategory() == IssueFilter::MapBoundsAndPaths);
    CHECK(tableView->model()->rowCount() == 0);

    // Restore All Issues
    selectFilterInCombo(IssueFilter::AllIssues);
    CHECK(panel.selectedCategory() == IssueFilter::AllIssues);
    CHECK(tableView->model()->rowCount() == 5);

    // Hide the Geometry & UV and Groups issues, then verify "Show hidden issues"
    // respects the currently selected category filter.
    const auto validators = map.worldNode().registeredValidators();
    for (const auto* issue : nonIntegerBrush->issues(validators))
    {
      map.setIssueHidden(*issue, true);
    }
    for (const auto* issue : emptyGroup->issues(validators))
    {
      map.setIssueHidden(*issue, true);
    }

    selectFilterInCombo(IssueFilter::GeometryAndUv);
    CHECK(panel.selectedCategory() == IssueFilter::GeometryAndUv);
    CHECK(tableView->model()->rowCount() == 0);
    CHECK(itemTextForFilter(IssueFilter::AllIssues) == "All Issues (3)");
    CHECK(itemTextForFilter(IssueFilter::GeometryAndUv) == "Geometry & UV (0)");
    CHECK(itemTextForFilter(IssueFilter::Groups) == "Groups (0)");

    showHiddenCheckBox->setChecked(true);
    QCoreApplication::processEvents();
    CHECK(panel.selectedCategory() == IssueFilter::GeometryAndUv);
    CHECK(itemTextForFilter(IssueFilter::AllIssues) == "All Issues (5)");
    CHECK(itemTextForFilter(IssueFilter::GeometryAndUv) == "Geometry & UV (1)");
    CHECK(itemTextForFilter(IssueFilter::Groups) == "Groups (1)");
    REQUIRE(tableView->model()->rowCount() == 1);
    CHECK(tableView->model()
            ->data(tableView->model()->index(0, 1))
            .toString()
            .contains("non-integer vertices"));

    // Reloading a fresh empty document resets selection to All Issues and all counts to 0
    REQUIRE(document.create(
      document.map().environmentConfig(),
      mdl::DefaultGameInfo,
      mdl::MapFormat::Standard,
      vm::bbox3d{8192.0}));
    QCoreApplication::processEvents();

    CHECK(panel.selectedCategory() == IssueFilter::AllIssues);
    CHECK(categoryCombo->currentText() == "All Issues (0)");
    CHECK(itemTextForFilter(IssueFilter::AllIssues) == "All Issues (0)");
    CHECK(
      itemTextForFilter(IssueFilter::EntitiesAndDefinitions)
      == "Entities & Definitions (0)");
    CHECK(itemTextForFilter(IssueFilter::PropertiesAndLinks) == "Properties & Links (0)");
    CHECK(itemTextForFilter(IssueFilter::GeometryAndUv) == "Geometry & UV (0)");
    CHECK(itemTextForFilter(IssueFilter::MapBoundsAndPaths) == "Map Bounds & Paths (0)");
    CHECK(itemTextForFilter(IssueFilter::Groups) == "Groups (0)");
    CHECK(itemTextForFilter(IssueFilter::Other) == "Other (0)");
    CHECK(tableView->model()->rowCount() == 0);
  }

  SECTION("minimumSizeHint stays compact for narrow docks")
  {
    const auto maxCompactWidth =
      std::max(340, panel.fontMetrics().horizontalAdvance(QString(48, QLatin1Char('n'))));
    CAPTURE(panel.minimumSizeHint().width(), maxCompactWidth);
    CHECK(panel.minimumSizeHint().width() <= maxCompactWidth);
  }

  SECTION("registered validators all classify into specific categories")
  {
    const auto validators = fixture.document().map().worldNode().registeredValidators();
    REQUIRE(!validators.empty());

    const auto masks = buildIssueCategoryMasks(validators);
    for (const auto* validator : validators)
    {
      REQUIRE(validator != nullptr);
      CAPTURE(validator->description());
      const auto category = classifyValidatorDescription(validator->description());
      CHECK(category != IssueCategory::Other);
      CHECK(issueCategoryForType(validator->type(), masks) == category);
    }
  }

  SECTION("validator filter editor updates category counts and visible rows")
  {
    auto& document = fixture.document();
    auto& map = document.map();
    const auto builder = mdl::BrushBuilder{
      map.worldNode().mapFormat(),
      map.worldBounds(),
      map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
      map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

    auto* entity = new mdl::EntityNode{mdl::Entity{{
      {"classname", "nonexistent_entity_class"},
      {"empty_prop", ""},
    }}};

    auto brushResult =
      builder.createCuboid(vm::bbox3d{{0.5, 0.0, 0.0}, {32.5, 32.0, 32.0}}, "brick");
    REQUIRE(brushResult.is_success());
    auto* nonIntegerBrush = new mdl::BrushNode{std::move(brushResult).value()};

    auto* emptyGroup = new mdl::GroupNode{mdl::Group{"EmptyGroup"}};

    auto* categoryCombo = panel.findChild<QComboBox*>("IssueBrowser_CategoryCombo");
    auto* tableView = panel.findChild<QTableView*>();
    auto* filterEditor = panel.findChild<FlagsPopupEditor*>();
    REQUIRE(categoryCombo != nullptr);
    REQUIRE(tableView != nullptr);
    REQUIRE(tableView->model() != nullptr);
    REQUIRE(filterEditor != nullptr);

    const auto itemTextForFilter = [&](const IssueFilter filter) {
      const auto index = categoryCombo->findData(static_cast<int>(filter), Qt::UserRole);
      REQUIRE(index >= 0);
      return categoryCombo->itemText(index);
    };

    REQUIRE(!mdl::addNodes(
               map, {{&mdl::parentForNodes(map), {entity, nonIntegerBrush, emptyGroup}}})
               .empty());
    REQUIRE(QTest::qWaitFor([&]() { return tableView->model()->rowCount() == 5; }, 3000));

    CHECK(itemTextForFilter(IssueFilter::AllIssues) == "All Issues (5)");
    CHECK(
      itemTextForFilter(IssueFilter::EntitiesAndDefinitions)
      == "Entities & Definitions (2)");

    const auto flagCheckBoxes = filterEditor->findChildren<QCheckBox*>();
    const auto missingDefIt =
      std::ranges::find_if(flagCheckBoxes, [](const auto* checkBox) {
        return checkBox->text() == "Missing entity definition";
      });
    REQUIRE(missingDefIt != flagCheckBoxes.end());
    auto* missingDefCheckBox = *missingDefIt;
    REQUIRE(missingDefCheckBox->isChecked());

    // Unchecking "Missing entity definition" reduces both All Issues and
    // Entities & Definitions counts and visible rows.
    missingDefCheckBox->click();
    QCoreApplication::processEvents();
    CHECK(!missingDefCheckBox->isChecked());
    CHECK(tableView->model()->rowCount() == 3);
    CHECK(itemTextForFilter(IssueFilter::AllIssues) == "All Issues (3)");
    CHECK(
      itemTextForFilter(IssueFilter::EntitiesAndDefinitions)
      == "Entities & Definitions (0)");

    // Re-checking restores both counts and rows.
    missingDefCheckBox->click();
    QCoreApplication::processEvents();
    CHECK(missingDefCheckBox->isChecked());
    CHECK(tableView->model()->rowCount() == 5);
    CHECK(itemTextForFilter(IssueFilter::AllIssues) == "All Issues (5)");
    CHECK(
      itemTextForFilter(IssueFilter::EntitiesAndDefinitions)
      == "Entities & Definitions (2)");
  }
}

TEST_CASE("IssueBrowser classifies all Doom3BFG registered validators")
{
  auto fixture = SidebarContextFixture{mdl::Doom3BFGFixtureConfig};
  const auto validators = fixture.document().map().worldNode().registeredValidators();
  REQUIRE(validators.size() >= 24u);

  const auto masks = buildIssueCategoryMasks(validators);
  for (const auto* validator : validators)
  {
    REQUIRE(validator != nullptr);
    CAPTURE(validator->description());
    const auto category = classifyValidatorDescription(validator->description());
    CHECK(category != IssueCategory::Other);
    CHECK(issueCategoryForType(validator->type(), masks) == category);
  }
}

} // namespace tb::ui

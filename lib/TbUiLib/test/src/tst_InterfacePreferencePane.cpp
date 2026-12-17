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
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTreeWidget>

#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"
#include "ui/AppControllerFixture.h"
#include "ui/CatchConfig.h"
#include "ui/InterfacePreferencePane.h"
#include "ui/RadialMenuConfig.h"
#include "ui/RadialMenuCustomizationModule.h"
#include "ui/ToolSidebarConfig.h"
#include "ui/ToolbarsCustomizationModule.h"

#include "kd/invoke.h"

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

TEST_CASE("InterfacePreferencePane")
{
  auto appControllerFixture = AppControllerFixture{};
  auto& prefs = PreferenceManager::instance();

  const auto origRadial = prefs.get(Preferences::RadialMenuConfig);
  const auto origSidebarLayout = prefs.get(Preferences::ToolSidebarLayout);
  const auto origSidebarLocked = prefs.get(Preferences::ToolSidebarLocked);

  const auto restorePrefs = kdl::invoke_later{[&]() {
    prefs.set(Preferences::RadialMenuConfig, origRadial);
    prefs.set(Preferences::ToolSidebarLayout, origSidebarLayout);
    prefs.set(Preferences::ToolSidebarLocked, origSidebarLocked);
    prefs.saveChanges();
  }};

  prefs.resetToDefault(Preferences::RadialMenuConfig);
  prefs.resetToDefault(Preferences::ToolSidebarLayout);
  prefs.resetToDefault(Preferences::ToolSidebarLocked);
  prefs.saveChanges();

  auto pane = InterfacePreferencePane{appControllerFixture.appController(), nullptr};

  REQUIRE(pane.canResetToDefaults());
  REQUIRE(pane.validate());

  auto* tabs = pane.tabWidget();
  REQUIRE(tabs != nullptr);
  REQUIRE(tabs->count() == 2);
  CHECK(tabs->tabText(0) == QStringLiteral("Radial Menu"));
  CHECK(tabs->tabText(1) == QStringLiteral("Toolbars"));

  auto* radialMod = qobject_cast<RadialMenuCustomizationModule*>(tabs->widget(0));
  auto* toolbarsMod = qobject_cast<ToolbarsCustomizationModule*>(tabs->widget(1));
  REQUIRE(radialMod != nullptr);
  REQUIRE(toolbarsMod != nullptr);

  SECTION("RadialMenuCustomizationModule edits wedge count, wedge categories, and Quick Access list")
  {
    CHECK(radialMod->wedgeCountSpinBox()->value() == 6);
    CHECK(radialMod->wedgeComboBoxes().size() == 6u);
    CHECK(radialMod->activeQuickAccessList()->count() == 6);

    // Change wedge count to 4
    radialMod->wedgeCountSpinBox()->setValue(4);
    CHECK(radialMod->wedgeComboBoxes().size() == 4u);

    auto saved =
      parseRadialMenuConfig(prefs.getPendingValue(Preferences::RadialMenuConfig));
    CHECK(saved.wedgeCount == 4u);
    CHECK(saved.wedgeCategoryIds.size() == 4u);

    // Assign wedge 0 to "properties"
    auto* combo0 = radialMod->wedgeComboBoxes()[0];
    const int propsIdx = combo0->findData(QStringLiteral("properties"));
    REQUIRE(propsIdx >= 0);
    combo0->setCurrentIndex(propsIdx);

    saved = parseRadialMenuConfig(prefs.getPendingValue(Preferences::RadialMenuConfig));
    CHECK(saved.wedgeCategoryIds[0] == QStringLiteral("properties"));

    // Add an available Quick Access action and verify no duplicates
    REQUIRE(radialMod->availableQuickAccessList()->count() > 0);
    radialMod->availableQuickAccessList()->setCurrentRow(0);
    const QString addedId =
      radialMod->availableQuickAccessList()->currentItem()->data(Qt::UserRole).toString();
    radialMod->addQuickAccessButton()->click();

    saved = parseRadialMenuConfig(prefs.getPendingValue(Preferences::RadialMenuConfig));
    CHECK(saved.quickAccessIds.size() == 7u);
    CHECK(saved.quickAccessIds.back() == addedId);

    // Move the added item up one slot
    radialMod->moveQuickAccessUpButton()->click();
    saved = parseRadialMenuConfig(prefs.getPendingValue(Preferences::RadialMenuConfig));
    CHECK(saved.quickAccessIds[5] == addedId);

    // Remove the item
    radialMod->removeQuickAccessButton()->click();
    saved = parseRadialMenuConfig(prefs.getPendingValue(Preferences::RadialMenuConfig));
    CHECK(saved.quickAccessIds.size() == 6u);

    // Reset to defaults restores 6 wedges & default Quick Access
    pane.resetToDefaults();
    CHECK(radialMod->wedgeCountSpinBox()->value() == 6);
    CHECK(
      parseRadialMenuConfig(prefs.getPendingValue(Preferences::RadialMenuConfig))
      == defaultRadialMenuConfig());
  }

  SECTION("ToolbarsCustomizationModule edits sidebar lock and island layout, and resets cleanly")
  {
    CHECK_FALSE(toolbarsMod->lockCheckBox()->isChecked());
    const auto defaultLayout = defaultToolSidebarLayout();
    CHECK(toolbarsMod->islandTree()->topLevelItemCount() == static_cast<int>(defaultLayout.islands.size()));

    // Toggle sidebar lock
    toolbarsMod->lockCheckBox()->setChecked(true);
    CHECK(prefs.getPendingValue(Preferences::ToolSidebarLocked) == true);

    // Select first entry in Island 1 and move it down within Island 1
    auto* island0 = toolbarsMod->islandTree()->topLevelItem(0);
    REQUIRE(island0 != nullptr);
    REQUIRE(island0->childCount() >= 2);
    auto* entry0 = island0->child(0);
    const QString firstId = entry0->data(0, Qt::UserRole).toString();
    const QString secondId = island0->child(1)->data(0, Qt::UserRole).toString();

    toolbarsMod->islandTree()->setCurrentItem(entry0);
    REQUIRE(toolbarsMod->moveDownButton()->isEnabled());
    toolbarsMod->moveDownButton()->click();

    auto savedLayout =
      parseToolSidebarLayout(prefs.getPendingValue(Preferences::ToolSidebarLayout));
    REQUIRE(savedLayout.islands.size() >= 1u);
    REQUIRE(savedLayout.islands[0].size() >= 2u);
    CHECK(savedLayout.islands[0][0] == secondId);
    CHECK(savedLayout.islands[0][1] == firstId);

    // Split selected entry into a new island
    REQUIRE(toolbarsMod->splitNewIslandButton()->isEnabled());
    toolbarsMod->splitNewIslandButton()->click();
    savedLayout =
      parseToolSidebarLayout(prefs.getPendingValue(Preferences::ToolSidebarLayout));
    CHECK(savedLayout.islands.size() == defaultLayout.islands.size() + 1u);

    // Reset to defaults restores both sidebar lock and default 3-island grouping
    pane.resetToDefaults();
    CHECK_FALSE(toolbarsMod->lockCheckBox()->isChecked());
    CHECK(prefs.getPendingValue(Preferences::ToolSidebarLocked) == false);
    CHECK(
      parseToolSidebarLayout(prefs.getPendingValue(Preferences::ToolSidebarLayout))
      == defaultToolSidebarLayout());
  }
}

} // namespace tb::ui

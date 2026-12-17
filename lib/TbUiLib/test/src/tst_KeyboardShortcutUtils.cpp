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

#include <QKeySequence>
#include <QLineEdit>
#include <QSortFilterProxyModel>
#include <QTabBar>

#include "base/KeySequence.h"
#include "base/Preference.h"
#include "base/PreferenceManager.h"
#include "ui/ActionContext.h"
#include "ui/ActionInfo.h"
#include "ui/ActionManager.h"
#include "ui/AppController.h"
#include "ui/AppControllerFixture.h"
#include "ui/CatchConfig.h"
#include "ui/KeyboardPreferencePane.h"
#include "ui/KeyboardShortcutModel.h"
#include "ui/KeyboardShortcutUtils.h"

#include "kd/invoke.h"

#include <filesystem>
#include <unordered_set>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

ActionInfo makeTestActionInfo(
  const ActionInfoType type,
  std::filesystem::path displayPath,
  const Preference<std::vector<KeySequence>>& pref,
  const ActionContext::Type context = ActionContext::Any)
{
  return ActionInfo{type, std::move(displayPath), context, pref};
}

} // namespace

TEST_CASE("KeyboardShortcutUtils")
{
  SECTION("Accepts supported shortcuts")
  {
    CHECK(isSupportedShortcut(QKeySequence{Qt::Key_A}));
    CHECK(isSupportedShortcut(QKeySequence{Qt::CTRL | Qt::Key_Return}));
  }

  SECTION("Rejects lock state keys")
  {
    CHECK(!isSupportedShortcut(QKeySequence{Qt::Key_CapsLock}));
    CHECK(!isSupportedShortcut(QKeySequence{Qt::CTRL | Qt::Key_CapsLock}));
    CHECK(!isSupportedShortcut(QKeySequence{Qt::Key_NumLock}));
    CHECK(!isSupportedShortcut(QKeySequence{Qt::Key_ScrollLock}));
  }

  SECTION("allShortcutCategories and shortcutCategoryLabel expose all 8 categories")
  {
    const auto categories = allShortcutCategories();
    REQUIRE(categories.size() == 8u);
    CHECK(categories.front() == ShortcutCategory::All);

    auto labels = std::unordered_set<QString>{};
    for (const auto cat : categories)
    {
      const auto label = shortcutCategoryLabel(cat);
      CHECK_FALSE(label.isEmpty());
      CHECK(labels.insert(label).second);
    }
  }

  SECTION("classifyShortcutCategory classifies actions across all 7 non-All categories")
  {
    const auto dummyPref = Preference<std::vector<KeySequence>>{
      "Test/Shortcut", std::vector<KeySequence>{}};
    const auto viewFilterPref = Preference<std::vector<KeySequence>>{
      "Controls/Map view/View Filter > Show textures", std::vector<KeySequence>{}};

    // FileAndGeneral
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "File/Save Document", dummyPref))
      == ShortcutCategory::FileAndGeneral);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Run/Compile Map...", dummyPref))
      == ShortcutCategory::FileAndGeneral);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Help/TrenchBroom Manual", dummyPref))
      == ShortcutCategory::FileAndGeneral);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Debug/Print Vertices", dummyPref))
      == ShortcutCategory::FileAndGeneral);

    // EditAndSelection
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Edit/Duplicate", dummyPref))
      == ShortcutCategory::EditAndSelection);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Selection/Select All", dummyPref))
      == ShortcutCategory::EditAndSelection);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Groups/Group Selected Objects", dummyPref))
      == ShortcutCategory::EditAndSelection);

    // ToolsAndGeometry
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Tools/Clip Tool", dummyPref))
      == ShortcutCategory::ToolsAndGeometry);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Edit/Tools/Brush Tool", dummyPref))
      == ShortcutCategory::ToolsAndGeometry);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Edit/CSG/Subtract", dummyPref))
      == ShortcutCategory::ToolsAndGeometry);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Edit/Vertices/Snap Vertices to Grid", dummyPref))
      == ShortcutCategory::ToolsAndGeometry);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Edit/Patches/Invert Patch Facing", dummyPref))
      == ShortcutCategory::ToolsAndGeometry);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::View, "Map View/Perform Clip", dummyPref))
      == ShortcutCategory::ToolsAndGeometry);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::View, "Map View/Perform Inset/Subtract", dummyPref))
      == ShortcutCategory::ToolsAndGeometry);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::View, "Map View/Decrease Sculpt Size", dummyPref))
      == ShortcutCategory::ToolsAndGeometry);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::View, "Map View/Cancel", dummyPref))
      == ShortcutCategory::ToolsAndGeometry);

    // TransformAndGrid
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Edit/Transform/Flip Horizontally", dummyPref))
      == ShortcutCategory::TransformAndGrid);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "View/Grid/Increase Grid Size", dummyPref))
      == ShortcutCategory::TransformAndGrid);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::View, "Map View/Move Forward", dummyPref))
      == ShortcutCategory::TransformAndGrid);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::View, "Map View/Roll Clockwise", dummyPref))
      == ShortcutCategory::TransformAndGrid);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::View, "Map View/Duplicate and Move Left", dummyPref))
      == ShortcutCategory::TransformAndGrid);

    // MaterialsAndUv
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Edit/Materials/Texture Lock", dummyPref))
      == ShortcutCategory::MaterialsAndUv);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "Edit/UV Lock", dummyPref))
      == ShortcutCategory::MaterialsAndUv);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::View, "Map View/Move Textures Up", dummyPref))
      == ShortcutCategory::MaterialsAndUv);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::View, "Map View/Reset texture alignment", dummyPref))
      == ShortcutCategory::MaterialsAndUv);

    // CameraAndView
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Key, "Map View/Fly Forward", dummyPref, ActionContext::FlyMode))
      == ShortcutCategory::CameraAndView);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Menu, "View/Camera/Focus Camera on Selection", dummyPref))
      == ShortcutCategory::CameraAndView);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::View, "Map View/Show Textures", viewFilterPref))
      == ShortcutCategory::CameraAndView);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::View, "Map View/Reset Camera Zoom", dummyPref))
      == ShortcutCategory::CameraAndView);

    // EntitiesAndTags
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::Tag, "Tags/Toggle Detail visible", dummyPref))
      == ShortcutCategory::EntitiesAndTags);
    CHECK(
      classifyShortcutCategory(makeTestActionInfo(
        ActionInfoType::EntityDefinition, "Entity Definitions/Create light", dummyPref))
      == ShortcutCategory::EntitiesAndTags);
  }

  SECTION("KeyboardShortcutModel CategoryRole and KeyboardPreferencePane category tab filtering")
  {
    auto appControllerFixture = AppControllerFixture{};
    auto& appController = appControllerFixture.appController();

    const auto restoreShortcuts = kdl::invoke_later{[&]() {
      appController.actionManager().resetAllKeySequences();
      PreferenceManager::instance().saveChanges();
    }};

    auto pane = KeyboardPreferencePane{appController, nullptr};
    auto* tabs = pane.categoryTabs();
    auto* model = pane.shortcutModel();
    auto* proxy = pane.proxyModel();
    REQUIRE(tabs != nullptr);
    REQUIRE(model != nullptr);
    REQUIRE(proxy != nullptr);

    CHECK(tabs->count() == 8);
    const int allCount = proxy->rowCount();
    REQUIRE(allCount > 0);
    CHECK(allCount == model->rowCount(QModelIndex{}));

    // Verify CategoryRole returns valid ShortcutCategory for every row
    for (int r = 0; r < model->rowCount(QModelIndex{}); ++r)
    {
      const auto catVal =
        model->data(model->index(r, 0), KeyboardShortcutModel::CategoryRole);
      REQUIRE(catVal.isValid());
      const auto cat = static_cast<ShortcutCategory>(catVal.toInt());
      CHECK(cat != ShortcutCategory::All);
    }

    // Switch to Tools & Geometry tab and verify every visible row belongs to it
    int toolsTabIndex = -1;
    for (int i = 0; i < tabs->count(); ++i)
    {
      if (
        static_cast<ShortcutCategory>(tabs->tabData(i).toInt())
        == ShortcutCategory::ToolsAndGeometry)
      {
        toolsTabIndex = i;
        break;
      }
    }
    REQUIRE(toolsTabIndex >= 0);

    tabs->setCurrentIndex(toolsTabIndex);
    const int toolsCount = proxy->rowCount();
    CHECK(toolsCount > 0);
    CHECK(toolsCount < allCount);
    for (int r = 0; r < toolsCount; ++r)
    {
      const auto srcIdx = proxy->mapToSource(proxy->index(r, 0));
      const auto cat = static_cast<ShortcutCategory>(
        model->data(srcIdx, KeyboardShortcutModel::CategoryRole).toInt());
      CHECK(cat == ShortcutCategory::ToolsAndGeometry);
    }

    // Verify '&' is escaped as '&&' in non-All QTabBar labels so Qt never strips it
    CHECK(tabs->tabText(toolsTabIndex).contains(QStringLiteral("Tools && Geometry")));

    // Verify MaxKeySequenceCountRole maps correctly through the filtered Camera & View tab
    int cameraTabIndex = -1;
    for (int i = 0; i < tabs->count(); ++i)
    {
      if (
        static_cast<ShortcutCategory>(tabs->tabData(i).toInt())
        == ShortcutCategory::CameraAndView)
      {
        cameraTabIndex = i;
        break;
      }
    }
    REQUIRE(cameraTabIndex >= 0);
    tabs->setCurrentIndex(cameraTabIndex);
    bool foundFlyForward = false;
    for (int r = 0; r < proxy->rowCount(); ++r)
    {
      const auto idx = proxy->index(r, 0);
      if (proxy->data(idx, Qt::DisplayRole).toString().contains(QStringLiteral("Fly Forward")))
      {
        foundFlyForward = true;
        CHECK(
          proxy->data(idx, KeyboardShortcutModel::MaxKeySequenceCountRole).toULongLong()
          == 1u);
        break;
      }
    }
    CHECK(foundFlyForward);

    // Switch back to Tools & Geometry tab and verify search filter excludes Context column
    tabs->setCurrentIndex(0);
    auto* searchBox = pane.findChild<QLineEdit*>(
      QStringLiteral("KeyboardPreferencePane_searchBox"));
    REQUIRE(searchBox != nullptr);
    searchBox->setText(QStringLiteral("any or no selection"));
    CHECK(proxy->rowCount() == 0);

    tabs->setCurrentIndex(toolsTabIndex);
    searchBox->setText(QStringLiteral("clip"));
    CHECK(proxy->rowCount() > 0);
    CHECK(proxy->rowCount() < toolsCount);

    searchBox->clear();
    tabs->setCurrentIndex(0);
    CHECK(proxy->rowCount() == allCount);

    // Cross-category conflict shows exact (n) badge on both affected tabs and All, and clears
    int editTabIndex = -1;
    for (int i = 0; i < tabs->count(); ++i)
    {
      if (
        static_cast<ShortcutCategory>(tabs->tabData(i).toInt())
        == ShortcutCategory::EditAndSelection)
      {
        editTabIndex = i;
        break;
      }
    }
    REQUIRE(editTabIndex >= 0);

    int rowA = -1;
    int rowB = -1;
    for (int r = 0; r < model->rowCount(QModelIndex{}); ++r)
    {
      const auto cat = static_cast<ShortcutCategory>(
        model->data(model->index(r, 0), KeyboardShortcutModel::CategoryRole).toInt());
      const auto ctx = model->data(model->index(r, 1), Qt::DisplayRole).toString();
      if (cat == ShortcutCategory::EditAndSelection && ctx.contains(QStringLiteral("any")) && rowA < 0)
      {
        rowA = r;
      }
      else if (cat == ShortcutCategory::ToolsAndGeometry && ctx.contains(QStringLiteral("any")) && rowB < 0)
      {
        rowB = r;
      }
      if (rowA >= 0 && rowB >= 0)
      {
        break;
      }
    }
    REQUIRE(rowA >= 0);
    REQUIRE(rowB >= 0);

    const auto origSeqA = model->data(model->index(rowA, 2), Qt::EditRole);
    const auto origSeqB = model->data(model->index(rowB, 2), Qt::EditRole);
    const auto conflictKey =
      QVariant::fromValue(QKeySequence{Qt::CTRL | Qt::ALT | Qt::SHIFT | Qt::Key_F11});

    REQUIRE(model->setData(model->index(rowA, 2), conflictKey, Qt::EditRole));
    REQUIRE(model->setData(model->index(rowB, 2), conflictKey, Qt::EditRole));

    CHECK(model->conflictCountForCategory(ShortcutCategory::EditAndSelection) >= 1u);
    CHECK(model->conflictCountForCategory(ShortcutCategory::ToolsAndGeometry) >= 1u);
    CHECK(model->conflictCountForCategory(ShortcutCategory::All) >= 2u);
    CHECK(tabs->tabText(editTabIndex).contains(QStringLiteral("(1)")));
    CHECK(tabs->tabText(toolsTabIndex).contains(QStringLiteral("(1)")));
    CHECK(tabs->tabText(0).contains(QStringLiteral("(")));

    REQUIRE(model->setData(model->index(rowA, 2), origSeqA, Qt::EditRole));
    REQUIRE(model->setData(model->index(rowB, 2), origSeqB, Qt::EditRole));
    CHECK_FALSE(tabs->tabText(editTabIndex).contains(QStringLiteral("(")));
    CHECK_FALSE(tabs->tabText(toolsTabIndex).contains(QStringLiteral("(")));
  }
}

} // namespace tb::ui

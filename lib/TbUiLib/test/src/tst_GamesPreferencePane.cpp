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
#include <QLineEdit>

#include "base/Preference.h"
#include "base/PreferenceManager.h"
#include "fs/TestEnvironment.h"
#include "mdl/GameConfig.h"
#include "mdl/GameConfigFixture.h"
#include "mdl/GameEngineConfig.h"
#include "mdl/GameEngineProfile.h"
#include "mdl/GameInfo.h"
#include "mdl/GameManager.h"
#include "ui/AppController.h"
#include "ui/AppControllerFixture.h"
#include "ui/CatchConfig.h"
#include "ui/GameToolAutoDetect.h"
#include "ui/GamesPreferencePane.h"
#include "ui/QPathUtils.h"

#include "kd/invoke.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

TEST_CASE("GamePreferencePane")
{
  auto appControllerFixture = AppControllerFixture{};
  auto env = fs::TestEnvironment{};

  // a preference of its own, which no other test sets, empty again afterwards
  auto gameInfo = mdl::detail::makeGameInfoFixture(mdl::DefaultGameInfo.gameConfig, {});
  gameInfo.prefabPathPreference = Preference<std::filesystem::path>{
    "Games/GamePreferencePaneTest/Prefab Path", std::filesystem::path{}};
  auto& prefabPath = gameInfo.prefabPathPreference;
  setPref(prefabPath, std::filesystem::path{});
  const auto clearPrefabPath =
    kdl::invoke_later{[&] { setPref(prefabPath, std::filesystem::path{}); }};

  auto pane = GamePreferencePane{appControllerFixture.appController(), nullptr, gameInfo};
  const auto* icon = pane.findChild<QAction*>("GamePreferencePane_prefabPathIcon");
  REQUIRE(icon != nullptr);

  SECTION("updateControls flags the stored Prefab Path")
  {
    // R8-ui-5: the box is filled under a signal blocker, which kept textChanged, and so
    // the icon, from following the stored value
    pane.updateControls();
    CHECK(icon->toolTip().isEmpty());
    CHECK(icon->icon().isNull());

    setPref(prefabPath, env.dir());
    pane.updateControls();
    CHECK(icon->toolTip().isEmpty());
    CHECK(icon->icon().isNull());

    setPref(prefabPath, env.dir() / "missing");
    pane.updateControls();
    CHECK(icon->toolTip() == "Directory not found");
    CHECK(!icon->icon().isNull());

    // R8-lib-4: the library takes a relative path for no path at all
    setPref(prefabPath, std::filesystem::path{"prefabs"});
    pane.updateControls();
    CHECK(icon->toolTip() == "Not an absolute path; the Prefab Path counts as unset");
    CHECK(!icon->icon().isNull());
  }

  SECTION("typing in the box flags the text")
  {
    auto* edit = qobject_cast<QLineEdit*>(icon->parent());
    REQUIRE(edit != nullptr);

    edit->setText("prefabs");
    CHECK(icon->toolTip() == "Not an absolute path; the Prefab Path counts as unset");

    edit->setText(pathAsQString(env.dir()));
    CHECK(icon->toolTip().isEmpty());

    edit->setText("");
    CHECK(icon->toolTip().isEmpty());
  }
}

TEST_CASE("GamePreferencePane Doom 3 auto-detect seam")
{
  constexpr auto doom3Config = R"json({
      "version": 9,
      "name": "Doom 3 BFG",
      "icon": "Icon.png",
      "fileformats": [
          { "format": "Doom3 (Valve)" }
      ],
      "filesystem": {
          "searchpath": "base",
          "packageformat": { "extension": ".pk4", "format": "zip" }
      },
      "materials": {
          "root": "textures",
          "extensions": [".tga"],
          "shaderSearchPath": "materials",
          "shaderExtensions": [".mtr"]
      },
      "entities": {
          "definitions": [],
          "defaultcolor": "0.6 0.6 0.6 1.0"
      },
      "tags": {
          "brush": [],
          "brushface": []
      },
      "compilationTools": [
          { "name": "rbdmap" },
          { "name": "rbdoom3bfg" },
          { "name": "aasrouterbake" }
      ]
  })json";

  const auto rbdmapExe = expectedToolExecutableFilename("rbdmap");
  const auto engineExe = expectedToolExecutableFilename("rbdoom3bfg");
  const auto routerExe = expectedToolExecutableFilename("aasrouterbake");
  REQUIRE(rbdmapExe.has_value());
  REQUIRE(engineExe.has_value());
  REQUIRE(routerExe.has_value());

  auto appControllerFixture = AppControllerFixture{[&](const auto& writeGameConfig) {
    writeGameConfig("Doom3BFG", doom3Config, std::nullopt, std::nullopt);
  }};
  auto& appController = appControllerFixture.appController();
  const auto* gameInfo = appController.gameManager().gameInfo("Doom 3 BFG");
  REQUIRE(gameInfo != nullptr);

  const auto findTool = [&](const std::string_view name) -> const mdl::CompilationTool& {
    const auto it = std::ranges::find_if(
      gameInfo->gameConfig.compilationTools,
      [&](const auto& tool) { return tool.name == name; });
    REQUIRE(it != gameInfo->gameConfig.compilationTools.end());
    return *it;
  };

  auto& prefs = PreferenceManager::instance();
  const auto& gamePathPref = gameInfo->gamePathPreference;
  const auto& rbdmapPref = findTool("rbdmap").pathPreference;
  const auto& enginePref = findTool("rbdoom3bfg").pathPreference;
  const auto& routerPref = findTool("aasrouterbake").pathPreference;

  const auto clearPrefs = [&]() {
    prefs.set(gamePathPref, std::filesystem::path{});
    prefs.set(rbdmapPref, std::filesystem::path{});
    prefs.set(enginePref, std::filesystem::path{});
    prefs.set(routerPref, std::filesystem::path{});
    prefs.saveChanges();
    QApplication::processEvents();
  };
  clearPrefs();
  const auto resetPrefs = kdl::invoke_later{[&]() { clearPrefs(); }};

  auto env = fs::TestEnvironment{};
  const auto gameDir = env.dir() / "doom3_install";
  env.createDirectory("doom3_install");
  env.createFile(std::filesystem::path{"doom3_install"} / *rbdmapExe, "");
  env.createFile(std::filesystem::path{"doom3_install"} / *engineExe, "");
  env.createFile(std::filesystem::path{"doom3_install"} / *routerExe, "");

  auto pane = GamePreferencePane{appController, nullptr, *gameInfo};
  const auto lineEdits = pane.findChildren<QLineEdit*>();
  REQUIRE(lineEdits.size() >= 6);

  // Set Game Path -> stages auto-detected tools.
  lineEdits[0]->setText(pathAsQString(gameDir));
  emit lineEdits[0]->editingFinished();
  pane.updateControls();

  REQUIRE(prefs.getPendingValue(gamePathPref) == gameDir);
  REQUIRE(pathFromQString(lineEdits[3]->text()) == gameDir / *rbdmapExe);

  // Clear rbdmap before clicking Apply/OK, then save changes (A5-9).
  lineEdits[3]->setText("");
  emit lineEdits[3]->editingFinished();
  prefs.saveChanges();
  QApplication::processEvents();
  QApplication::processEvents();

  CHECK(prefs.get(rbdmapPref).empty());
  CHECK(prefs.get(enginePref) == gameDir / *engineExe);
  CHECK(prefs.get(routerPref) == gameDir / *routerExe);
  REQUIRE(gameInfo->gameEngineConfig.profiles.size() == 1u);
  CHECK(gameInfo->gameEngineConfig.profiles.front().path == gameDir / *engineExe);
}

} // namespace tb::ui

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

#include "TestPreferenceStore.h"
#include "base/Logger.h"
#include "base/Preference.h"
#include "base/PreferenceManager.h"
#include "fs/TestEnvironment.h"
#include "mdl/GameConfig.h"
#include "mdl/GameEngineConfig.h"
#include "mdl/GameEngineProfile.h"
#include "mdl/GameInfo.h"
#include "mdl/GameManager.h"
#include "ui/CatchConfig.h"
#include "ui/GameToolAutoDetect.h"

#include "kd/ranges/contains.h"
#include "kd/result.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

class CaptureLogger : public Logger
{
public:
  std::vector<std::pair<LogLevel, std::string>> entries;

private:
  void doLog(const LogLevel level, const std::string_view message) override
  {
    entries.emplace_back(level, std::string{message});
  }
};

constexpr auto Doom3GameConfigJson = R"json({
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

mdl::GameManager createDoom3GameManager(
  fs::TestEnvironment& env, const std::optional<std::string_view> engineProfilesJson)
{
  const auto gamesDir = env.dir() / "games";
  const auto userDir = env.dir() / "user";
  env.createDirectory("games/Doom3BFG");
  env.createDirectory("user");
  env.createFile("games/Doom3BFG/GameConfig.cfg", Doom3GameConfigJson);
  if (engineProfilesJson)
  {
    env.createFile("games/Doom3BFG/GameEngineProfiles.cfg", *engineProfilesJson);
  }

  return mdl::initializeGameManager({gamesDir}, userDir)
         | kdl::transform([](auto manager, const auto&) { return manager; })
         | kdl::value();
}

const mdl::CompilationTool& requireTool(
  const mdl::GameInfo& info, const std::string_view name)
{
  const auto it = std::ranges::find_if(
    info.gameConfig.compilationTools,
    [&](const auto& tool) { return tool.name == name; });
  REQUIRE(it != info.gameConfig.compilationTools.end());
  return *it;
}

} // namespace

TEST_CASE("GameToolAutoDetect")
{
  const auto rbdmapExe = expectedToolExecutableFilename("rbdmap");
  const auto engineExe = expectedToolExecutableFilename("rbdoom3bfg");
  const auto routerExe = expectedToolExecutableFilename("aasrouterbake");
  REQUIRE(rbdmapExe.has_value());
  REQUIRE(engineExe.has_value());
  REQUIRE(routerExe.has_value());

  SECTION("finds all tools and adds an engine profile when none exists")
  {
    auto env = fs::TestEnvironment{};
    auto gameManager = createDoom3GameManager(env, std::nullopt);
    const auto* gameInfo = gameManager.gameInfo("Doom 3 BFG");
    REQUIRE(gameInfo != nullptr);
    REQUIRE(gameInfo->gameEngineConfig.profiles.empty());

    const auto gameDir = std::filesystem::path{"doom3_install"};
    env.createDirectory(gameDir);
    env.createFile(gameDir / *rbdmapExe, "");
    env.createFile(gameDir / *engineExe, "");
    env.createFile(gameDir / *routerExe, "");

    auto prefs = PreferenceManager{std::make_unique<TestPreferenceStore>(), false};
    auto logger = CaptureLogger{};

    const auto result = autoDetectGameToolsAndEngines(
      gameManager, *gameInfo, env.dir() / gameDir, prefs, logger);

    CHECK(kdl::ranges::contains(result.filledTools, "rbdmap"));
    CHECK(kdl::ranges::contains(result.filledTools, "rbdoom3bfg"));
    CHECK(kdl::ranges::contains(result.filledTools, "aasrouterbake"));
    CHECK(result.missingTools.empty());
    CHECK(result.updatedEngineProfiles);

    CHECK(
      prefs.get(requireTool(*gameInfo, "rbdmap").pathPreference)
      == env.dir() / gameDir / *rbdmapExe);
    CHECK(
      prefs.get(requireTool(*gameInfo, "rbdoom3bfg").pathPreference)
      == env.dir() / gameDir / *engineExe);
    CHECK(
      prefs.get(requireTool(*gameInfo, "aasrouterbake").pathPreference)
      == env.dir() / gameDir / *routerExe);

    REQUIRE(gameInfo->gameEngineConfig.profiles.size() == 1u);
    CHECK(gameInfo->gameEngineConfig.profiles.front().id == "doom3bfg-rbdoom3bfg");
    CHECK(
      gameInfo->gameEngineConfig.profiles.front().path
      == env.dir() / gameDir / *engineExe);
  }

  SECTION("leaves missing rbdmap empty, fills engine, and logs a warning")
  {
    auto env = fs::TestEnvironment{};
    auto gameManager = createDoom3GameManager(env, std::nullopt);
    const auto* gameInfo = gameManager.gameInfo("Doom 3 BFG");
    REQUIRE(gameInfo != nullptr);

    const auto gameDir = std::filesystem::path{"doom3_engine_only"};
    env.createDirectory(gameDir);
    env.createFile(gameDir / *engineExe, "");

    auto prefs = PreferenceManager{std::make_unique<TestPreferenceStore>(), true};
    auto logger = CaptureLogger{};

    const auto result = autoDetectGameToolsAndEngines(
      gameManager, *gameInfo, env.dir() / gameDir, prefs, logger);

    CHECK(result.filledTools == std::vector<std::string>{"rbdoom3bfg"});
    CHECK(kdl::ranges::contains(result.missingTools, "rbdmap"));
    CHECK(kdl::ranges::contains(result.missingTools, "aasrouterbake"));
    CHECK(result.updatedEngineProfiles);

    CHECK(prefs.get(requireTool(*gameInfo, "rbdmap").pathPreference).empty());
    CHECK(
      prefs.get(requireTool(*gameInfo, "rbdoom3bfg").pathPreference)
      == env.dir() / gameDir / *engineExe);
    CHECK(
      std::ranges::any_of(logger.entries, [](const auto& entry) {
        return entry.first == LogLevel::Warn
               && entry.second.find("rbdmap") != std::string::npos;
      }));
  }

  SECTION("never overwrites paths already set by the mapper")
  {
    auto env = fs::TestEnvironment{};
    const auto existingEngineProfiles = R"({
      "version": 1,
      "profiles": [
        {
          "id": "doom3bfg-rbdoom3bfg",
          "name": "RBDoom3BFG",
          "parameters": "+devmap ${MAP_BASE_NAME}",
          "path": "/custom/RBDoom3BFG"
        },
        {
          "id": "doom3bfg-rbdoom3bfg-test",
          "name": "RBDoom3BFG test export",
          "parameters": "+devmap _test/${MAP_BASE_NAME}",
          "path": ""
        }
      ]
    })";
    auto gameManager = createDoom3GameManager(env, existingEngineProfiles);
    const auto* gameInfo = gameManager.gameInfo("Doom 3 BFG");
    REQUIRE(gameInfo != nullptr);

    const auto gameDir = std::filesystem::path{"doom3_install"};
    env.createDirectory(gameDir);
    env.createFile(gameDir / *rbdmapExe, "");
    env.createFile(gameDir / *engineExe, "");
    env.createFile(gameDir / *routerExe, "");

    auto prefs = PreferenceManager{std::make_unique<TestPreferenceStore>(), true};
    const auto customRbdmap = std::filesystem::path{"/custom/my_rbdmap"};
    prefs.set(requireTool(*gameInfo, "rbdmap").pathPreference, customRbdmap);

    auto logger = CaptureLogger{};
    const auto result = autoDetectGameToolsAndEngines(
      gameManager, *gameInfo, env.dir() / gameDir, prefs, logger);

    CHECK_FALSE(kdl::ranges::contains(result.filledTools, "rbdmap"));
    CHECK(kdl::ranges::contains(result.filledTools, "rbdoom3bfg"));
    CHECK(kdl::ranges::contains(result.filledTools, "aasrouterbake"));
    CHECK(prefs.get(requireTool(*gameInfo, "rbdmap").pathPreference) == customRbdmap);

    REQUIRE(gameInfo->gameEngineConfig.profiles.size() == 2u);
    CHECK(
      gameInfo->gameEngineConfig.profiles[0].path
      == std::filesystem::path{"/custom/RBDoom3BFG"});
    CHECK(
      gameInfo->gameEngineConfig.profiles[1].path == env.dir() / gameDir / *engineExe);
  }

  SECTION("staging in Preferences honors Cancel without writing engine config")
  {
    auto env = fs::TestEnvironment{};
    auto gameManager = createDoom3GameManager(env, std::nullopt);
    const auto* gameInfo = gameManager.gameInfo("Doom 3 BFG");
    REQUIRE(gameInfo != nullptr);

    const auto gameDir = std::filesystem::path{"doom3_install"};
    env.createDirectory(gameDir);
    env.createFile(gameDir / *rbdmapExe, "");
    env.createFile(gameDir / *engineExe, "");

    auto prefs = PreferenceManager{std::make_unique<TestPreferenceStore>(), false};
    const auto result =
      autoDetectToolPreferences(*gameInfo, env.dir() / gameDir, prefs);

    CHECK(kdl::ranges::contains(result.filledTools, "rbdmap"));
    CHECK(kdl::ranges::contains(result.filledTools, "rbdoom3bfg"));
    CHECK(
      prefs.getPendingValue(requireTool(*gameInfo, "rbdmap").pathPreference)
      == env.dir() / gameDir / *rbdmapExe);
    CHECK(prefs.get(requireTool(*gameInfo, "rbdmap").pathPreference).empty());
    CHECK(gameInfo->gameEngineConfig.profiles.empty());

    // Simulating Cancel in Preferences discards all staged values.
    prefs.discardChanges();
    CHECK(prefs.getPendingValue(requireTool(*gameInfo, "rbdmap").pathPreference).empty());
    CHECK(prefs.get(requireTool(*gameInfo, "rbdmap").pathPreference).empty());
    CHECK(gameInfo->gameEngineConfig.profiles.empty());
  }

  SECTION("autoDetectGameToolsAndEngines does not commit unrelated pending preferences")
  {
    auto env = fs::TestEnvironment{};
    auto gameManager = createDoom3GameManager(env, std::nullopt);
    const auto* gameInfo = gameManager.gameInfo("Doom 3 BFG");
    REQUIRE(gameInfo != nullptr);

    const auto gameDir = std::filesystem::path{"doom3_pending"};
    env.createDirectory(gameDir);
    env.createFile(gameDir / *rbdmapExe, "");
    env.createFile(gameDir / *engineExe, "");

    auto prefs = PreferenceManager{std::make_unique<TestPreferenceStore>(), false};
    const auto unrelatedPref =
      Preference<std::string>{"Test/UnrelatedPendingPref", "original"};
    prefs.set(unrelatedPref, std::string{"modified"});
    REQUIRE(prefs.get(unrelatedPref) == "original");
    REQUIRE(prefs.getPendingValue(unrelatedPref) == "modified");

    auto logger = CaptureLogger{};
    const auto result = autoDetectGameToolsAndEngines(
      gameManager, *gameInfo, env.dir() / gameDir, prefs, logger);

    CHECK(kdl::ranges::contains(result.filledTools, "rbdmap"));
    CHECK(
      prefs.get(requireTool(*gameInfo, "rbdmap").pathPreference)
      == env.dir() / gameDir / *rbdmapExe);
    // Unrelated pending preference must remain uncommitted (A5-9).
    CHECK(prefs.get(unrelatedPref) == "original");
    CHECK(prefs.getPendingValue(unrelatedPref) == "modified");
    CHECK(prefs.hasUnsavedChanges());
  }

  SECTION("autoDetectGameEngineProfiles populates engine without modifying tool preferences")
  {
    auto env = fs::TestEnvironment{};
    auto gameManager = createDoom3GameManager(env, std::nullopt);
    const auto* gameInfo = gameManager.gameInfo("Doom 3 BFG");
    REQUIRE(gameInfo != nullptr);

    const auto gameDir = std::filesystem::path{"doom3_engine_profile"};
    env.createDirectory(gameDir);
    env.createFile(gameDir / *rbdmapExe, "");
    env.createFile(gameDir / *engineExe, "");

    auto logger = CaptureLogger{};
    CHECK(autoDetectGameEngineProfiles(gameManager, *gameInfo, env.dir() / gameDir, logger));
    REQUIRE(gameInfo->gameEngineConfig.profiles.size() == 1u);
    CHECK(
      gameInfo->gameEngineConfig.profiles.front().path
      == env.dir() / gameDir / *engineExe);
  }
}

} // namespace tb::ui

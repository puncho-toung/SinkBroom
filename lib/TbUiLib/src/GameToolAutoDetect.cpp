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

#include "ui/GameToolAutoDetect.h"

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "fs/DiskIO.h"
#include "fs/PathInfo.h"
#include "mdl/GameConfig.h"
#include "mdl/GameEngineConfig.h"
#include "mdl/GameEngineProfile.h"
#include "mdl/GameInfo.h"
#include "mdl/GameManager.h"

#include "kd/result.h"
#include "kd/string_compare.h"
#include "kd/string_utils.h"

#include <algorithm>
#include <utility>

namespace tb::ui
{
namespace
{

constexpr auto DefaultDoom3EngineProfileId = "doom3bfg-rbdoom3bfg";
constexpr auto TestDoom3EngineProfileId = "doom3bfg-rbdoom3bfg-test";
constexpr auto DefaultDoom3EngineParams =
  R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game ${MODS[-1]} +devmap ${MAP_BASE_NAME})";

bool isMatchingDoom3EngineProfile(const mdl::GameEngineProfile& profile)
{
  return profile.id == DefaultDoom3EngineProfileId
         || profile.id == TestDoom3EngineProfileId
         || kdl::ci::str_contains(profile.name, "rbdoom3bfg");
}

} // namespace

std::optional<std::filesystem::path> findToolExecutable(
  const std::filesystem::path& gamePath, const std::string_view toolName)
{
  if (gamePath.empty() || fs::Disk::pathInfo(gamePath) != fs::PathInfo::Directory)
  {
    return std::nullopt;
  }

  const auto exeFilename = expectedToolExecutableFilename(toolName);
  if (!exeFilename)
  {
    return std::nullopt;
  }

  const auto candidate = gamePath / *exeFilename;
  if (fs::Disk::pathInfo(candidate) == fs::PathInfo::File)
  {
    return candidate;
  }

#if !defined(_WIN32)
  if (kdl::ci::str_is_equal(toolName, "rbdoom3bfg"))
  {
    const auto lowerCandidate = gamePath / "rbdoom3bfg";
    if (fs::Disk::pathInfo(lowerCandidate) == fs::PathInfo::File)
    {
      return lowerCandidate;
    }
  }
#endif

  return std::nullopt;
}

std::optional<std::filesystem::path> expectedToolExecutableFilename(
  const std::string_view toolName)
{
#if defined(_WIN32)
  if (kdl::ci::str_is_equal(toolName, "rbdmap"))
  {
    return std::filesystem::path{"rbdmap.exe"};
  }
  if (kdl::ci::str_is_equal(toolName, "rbdoom3bfg"))
  {
    return std::filesystem::path{"RBDoom3BFG.exe"};
  }
  if (kdl::ci::str_is_equal(toolName, "aasrouterbake"))
  {
    return std::filesystem::path{"aasrouterbake.exe"};
  }
#else
  if (kdl::ci::str_is_equal(toolName, "rbdmap"))
  {
    return std::filesystem::path{"rbdmap"};
  }
  if (kdl::ci::str_is_equal(toolName, "rbdoom3bfg"))
  {
    return std::filesystem::path{"RBDoom3BFG"};
  }
  if (kdl::ci::str_is_equal(toolName, "aasrouterbake"))
  {
    return std::filesystem::path{"aasrouterbake"};
  }
#endif
  return std::nullopt;
}

bool supportsDoom3ToolAutoDetect(const mdl::GameInfo& gameInfo)
{
  if (kdl::ci::str_is_equal(gameInfo.gameConfig.name, "Doom 3 BFG"))
  {
    return true;
  }

  return std::ranges::any_of(
    gameInfo.gameConfig.compilationTools, [](const auto& tool) {
      return expectedToolExecutableFilename(tool.name).has_value();
    });
}

AutoDetectResult autoDetectToolPreferences(
  const mdl::GameInfo& gameInfo,
  const std::filesystem::path& gamePath,
  PreferenceManager& prefs)
{
  auto result = AutoDetectResult{};
  if (gamePath.empty() || fs::Disk::pathInfo(gamePath) != fs::PathInfo::Directory)
  {
    return result;
  }

  for (const auto& tool : gameInfo.gameConfig.compilationTools)
  {
    if (!expectedToolExecutableFilename(tool.name))
    {
      continue;
    }

    if (!prefs.getPendingValue(tool.pathPreference).empty())
    {
      continue;
    }

    if (const auto foundPath = findToolExecutable(gamePath, tool.name))
    {
      prefs.set(tool.pathPreference, *foundPath);
      result.filledTools.push_back(tool.name);
    }
    else
    {
      result.missingTools.push_back(tool.name);
    }
  }

  return result;
}

bool autoDetectGameEngineProfiles(
  mdl::GameManager& gameManager,
  const mdl::GameInfo& gameInfo,
  const std::filesystem::path& gamePath,
  Logger& logger)
{
  if (
    !supportsDoom3ToolAutoDetect(gameInfo) || gamePath.empty()
    || fs::Disk::pathInfo(gamePath) != fs::PathInfo::Directory)
  {
    return false;
  }

  const auto enginePath = findToolExecutable(gamePath, "rbdoom3bfg");
  if (!enginePath)
  {
    return false;
  }

  auto engineConfig = gameInfo.gameEngineConfig;
  auto engineChanged = false;

  if (engineConfig.profiles.empty())
  {
    engineConfig.profiles.push_back(mdl::GameEngineProfile{
      .id = DefaultDoom3EngineProfileId,
      .name = "RBDoom3BFG",
      .path = *enginePath,
      .parameterSpec = DefaultDoom3EngineParams,
    });
    engineChanged = true;
  }
  else
  {
    for (auto& profile : engineConfig.profiles)
    {
      if (profile.path.empty() && isMatchingDoom3EngineProfile(profile))
      {
        profile.path = *enginePath;
        engineChanged = true;
      }
    }
  }

  if (!engineChanged)
  {
    return false;
  }

  auto updated = false;
  gameManager.updateGameEngineConfig(
    gameInfo.gameConfig.name, std::move(engineConfig), logger)
    | kdl::transform([&]() { updated = true; })
    | kdl::transform_error([&](const auto& e) {
        logger.error() << "Auto-detect failed to update game engine profiles: " << e.msg;
      });

  if (updated)
  {
    logger.info() << "Auto-detected game engine profile for " << gameInfo.gameConfig.name
                  << " in " << gamePath;
  }
  return updated;
}

AutoDetectResult autoDetectGameToolsAndEngines(
  mdl::GameManager& gameManager,
  const mdl::GameInfo& gameInfo,
  const std::filesystem::path& gamePath,
  PreferenceManager& prefs,
  Logger& logger)
{
  auto result = AutoDetectResult{};
  if (
    !supportsDoom3ToolAutoDetect(gameInfo) || gamePath.empty()
    || fs::Disk::pathInfo(gamePath) != fs::PathInfo::Directory)
  {
    return result;
  }

  for (const auto& tool : gameInfo.gameConfig.compilationTools)
  {
    if (!expectedToolExecutableFilename(tool.name))
    {
      continue;
    }

    if (
      !prefs.get(tool.pathPreference).empty()
      || !prefs.getPendingValue(tool.pathPreference).empty())
    {
      continue;
    }

    if (const auto foundPath = findToolExecutable(gamePath, tool.name))
    {
      prefs.setAndSave(tool.pathPreference, *foundPath);
      result.filledTools.push_back(tool.name);
    }
    else
    {
      result.missingTools.push_back(tool.name);
    }
  }

  result.updatedEngineProfiles =
    autoDetectGameEngineProfiles(gameManager, gameInfo, gamePath, logger);

  if (!result.filledTools.empty())
  {
    logger.info() << "Auto-detected compilation tools for " << gameInfo.gameConfig.name
                  << " in " << gamePath << ": " << kdl::str_join(result.filledTools, ", ");
  }
  if (!result.missingTools.empty())
  {
    logger.warn() << "Auto-detect for " << gameInfo.gameConfig.name
                  << ": could not find " << kdl::str_join(result.missingTools, ", ")
                  << " in " << gamePath;
  }

  return result;
}

} // namespace tb::ui

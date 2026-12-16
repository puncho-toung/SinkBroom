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

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tb
{
class Logger;
class PreferenceManager;

namespace mdl
{
struct GameInfo;
class GameManager;
} // namespace mdl

namespace ui
{

struct AutoDetectResult
{
  std::vector<std::string> filledTools;
  std::vector<std::string> missingTools;
  bool updatedEngineProfiles = false;
};

/**
 * Returns the platform-specific executable filename searched for a known Doom 3 BFG
 * compilation tool ("rbdmap", "rbdoom3bfg", "aasrouterbake"), or nullopt for unknown
 * tool names.
 */
std::optional<std::filesystem::path> expectedToolExecutableFilename(
  std::string_view toolName);

/**
 * Looks for the known Doom 3 BFG compilation tool executable directly inside `gamePath`.
 */
std::optional<std::filesystem::path> findToolExecutable(
  const std::filesystem::path& gamePath, std::string_view toolName);

/**
 * Returns whether the given game uses Doom 3 BFG tool auto-detection.
 */
bool supportsDoom3ToolAutoDetect(const mdl::GameInfo& gameInfo);

/**
 * Searches `gamePath` for known Doom 3 BFG compilation tools and stages any empty tool
 * path preferences in `prefs`. Reads pending values so user edits in the Preferences
 * dialog are never overwritten, and does NOT touch GameEngineConfig so cancelling the
 * Preferences dialog leaves disk state unchanged.
 */
AutoDetectResult autoDetectToolPreferences(
  const mdl::GameInfo& gameInfo,
  const std::filesystem::path& gamePath,
  PreferenceManager& prefs);

/**
 * Populates empty Doom 3 BFG engine profile paths (or adds a default RBDoom3BFG engine
 * profile when none exists) from `gamePath`. Never overwrites existing non-empty paths.
 */
bool autoDetectGameEngineProfiles(
  mdl::GameManager& gameManager,
  const mdl::GameInfo& gameInfo,
  const std::filesystem::path& gamePath,
  Logger& logger);

/**
 * Searches `gamePath` for known Doom 3 BFG compilation tools and engine executables,
 * populates empty committed tool path preferences, fills empty engine profile paths (or
 * adds a default RBDoom3BFG engine profile when none exists), and logs warnings for
 * missing tools. Never overwrites paths already set by the mapper.
 */
AutoDetectResult autoDetectGameToolsAndEngines(
  mdl::GameManager& gameManager,
  const mdl::GameInfo& gameInfo,
  const std::filesystem::path& gamePath,
  PreferenceManager& prefs,
  Logger& logger);

} // namespace ui
} // namespace tb

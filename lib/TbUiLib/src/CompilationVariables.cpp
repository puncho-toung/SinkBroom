/*
 Copyright (C) 2010 Kristian Duske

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

#include "ui/CompilationVariables.h"

#include "base/PreferenceManager.h"
#include "mdl/GameInfo.h" // IWYU pragma: keep
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/Map_World.h"
#include "mdl/QuickCompileConfig.h"
#include "ui/SystemPaths.h"

#include "kd/path_utils.h"
#include "kd/ranges/to.h"
#include "kd/string_compare.h"
#include "kd/string_utils.h"
#include "kd/vector_utils.h"

#include <algorithm>
#include <filesystem>
#include <ranges>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace tb::ui
{
namespace
{

std::filesystem::path normalizeDirectory(std::filesystem::path dir)
{
  dir = dir.lexically_normal();
  while (!dir.empty() && !dir.has_filename() && dir.has_parent_path()
         && dir.parent_path() != dir)
  {
    dir = dir.parent_path();
  }
  return dir;
}

bool sameDirectory(const std::filesystem::path& lhs, const std::filesystem::path& rhs)
{
  auto ec = std::error_code{};
  if (std::filesystem::equivalent(lhs, rhs, ec) && !ec)
  {
    return true;
  }
#if defined(_WIN32)
  return kdl::ci::str_is_equal(lhs.generic_string(), rhs.generic_string());
#else
  return lhs == rhs;
#endif
}

std::string computeMapRelName(
  const std::filesystem::path& mapPath,
  const std::filesystem::path& gamePath,
  const std::vector<std::string>& mods,
  const std::string& fallbackBaseName)
{
  if (gamePath.empty() || !mapPath.is_absolute())
  {
    return fallbackBaseName;
  }

  const auto cleanGamePath =
    kdl::parse_path(mdl::sanitizeGameDirPath(gamePath.string()));
  const auto mapDir = normalizeDirectory(mapPath.parent_path());

  for (auto modIt = mods.rbegin(); modIt != mods.rend(); ++modIt)
  {
    if (modIt->empty())
    {
      continue;
    }

    const auto mapsDir = normalizeDirectory(cleanGamePath / *modIt / "maps");
    auto components = std::vector<std::string>{};
    for (auto dir = mapDir;;)
    {
      if (sameDirectory(dir, mapsDir))
      {
        std::ranges::reverse(components);
        components.push_back(fallbackBaseName);
        return kdl::str_join(components, "/");
      }

      const auto parent = dir.parent_path();
      if (parent == dir || parent.empty())
      {
        break;
      }
      components.push_back(dir.filename().string());
      dir = parent;
    }
  }

  return fallbackBaseName;
}

} // namespace

CommonVariables::CommonVariables(const mdl::Map& map)
{
  const auto filename = map.path().filename();
  const auto gamePath = pref(map.gameInfo().gamePathPreference);

  auto mods = std::vector<std::string>{};
  mods.push_back(defaultMod(map));
  kdl::vec_append(mods, enabledMods(map));

  const auto mapBaseName = kdl::path_remove_extension(filename).string();
  const auto mapRelName = computeMapRelName(map.path(), gamePath, mods, mapBaseName);

  using namespace CompilationVariableNames;
  set(MAP_BASE_NAME, el::Value{mapBaseName});
  set(MAP_REL_NAME, el::Value{mapRelName});
  set(GAME_DIR_PATH, el::Value{mdl::sanitizeGameDirPath(gamePath.string())});
  set(
    MODS,
    el::Value{
      mods | std::views::transform([](const auto& mod) { return el::Value{mod}; })
      | kdl::ranges::to<std::vector>()});

  for (const auto& tool : map.gameInfo().gameConfig.compilationTools)
  {
    const auto toolPath = pref(tool.pathPreference);

    // e.g. variable name might be "qbsp", and the value is the path to the user's local
    // qbsp executable
    set(tool.name, el::Value{toolPath.string()});
  }
}

CommonCompilationVariables::CommonCompilationVariables(const mdl::Map& map)
  : CommonVariables{map}
{
  const auto filename = map.path().filename();
  const auto filePath = map.path().parent_path();
  const auto appPath = SystemPaths::appDirectory();

  using namespace CompilationVariableNames;
  set(MAP_FULL_NAME, el::Value{filename.string()});
  set(MAP_DIR_PATH, el::Value{filePath.string()});
  set(APP_DIR_PATH, el::Value{appPath.string()});
}

CompilationWorkDirVariables::CompilationWorkDirVariables(const mdl::Map& map)
  : CommonCompilationVariables{map}
{
}

CompilationVariables::CompilationVariables(
  const mdl::Map& map, const std::string& workDir)
  : CommonCompilationVariables{map}
{
  const auto cpuCount = size_t(std::max(std::thread::hardware_concurrency(), 1u));

  using namespace CompilationVariableNames;
  set(CPU_COUNT, el::Value{cpuCount});
  set(WORK_DIR_PATH, el::Value{workDir});
}

LaunchGameEngineVariables::LaunchGameEngineVariables(const mdl::Map& map)
  : CommonVariables{map}
{
}

} // namespace tb::ui

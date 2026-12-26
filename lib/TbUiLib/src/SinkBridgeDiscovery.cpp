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

#include "SinkBridgeDiscovery.h"

#include "base/PreferenceManager.h"
#include "mdl/GameConfig.h"
#include "mdl/GameEngineConfig.h"
#include "mdl/GameEngineProfile.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"

#include "kd/string_compare.h"

namespace tb::ui
{

std::vector<std::filesystem::path> collectSinkBridgeEngineCandidates(const mdl::Map& map)
{
  auto candidates = std::vector<std::filesystem::path>{};
  const auto& gameInfo = map.gameInfo();
  const auto gamePath = map.gamePath();

  // Prefer configured engine profiles residing inside the current game folder first,
  // then any other configured engine profile for this game.
  for (const auto& profile : gameInfo.gameEngineConfig.profiles)
  {
    if (!profile.path.empty() && profile.path.parent_path() == gamePath)
    {
      candidates.push_back(profile.path);
    }
  }
  for (const auto& profile : gameInfo.gameEngineConfig.profiles)
  {
    if (!profile.path.empty() && profile.path.parent_path() != gamePath)
    {
      candidates.push_back(profile.path);
    }
  }
  for (const auto& tool : gameInfo.gameConfig.compilationTools)
  {
    if (kdl::ci::str_is_equal(tool.name, "rbdoom3bfg"))
    {
      const auto toolPath = pref(tool.pathPreference);
      if (!toolPath.empty())
      {
        candidates.push_back(toolPath);
      }
    }
  }
  return candidates;
}

} // namespace tb::ui

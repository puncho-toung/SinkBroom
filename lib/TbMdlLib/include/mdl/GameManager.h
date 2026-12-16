/*
 Copyright (C) 2025 Kristian Duske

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

#include "base/Notifier.h"
#include "mdl/CompilationConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/LightPresets.h"
#include "mdl/MaterialKeywords.h"
#include "mdl/QuickCompileConfig.h"

#include <map>
#include <memory>
#include <string_view>
#include <vector>

namespace tb
{
class Logger;

namespace fs
{
class WritableFileSystem;
} // namespace fs

namespace mdl
{

class GameManager
{
private:
  std::unique_ptr<fs::WritableFileSystem> m_configFs;
  std::vector<GameInfo> m_gameInfos;

public:
  Notifier<const GameInfo&> compilationConfigDidChangeNotifier;
  Notifier<const GameInfo&> gameEngineConfigDidChangeNotifier;
  Notifier<const GameInfo&> lightPresetConfigDidChangeNotifier;
  Notifier<const GameInfo&> materialKeywordConfigDidChangeNotifier;
  Notifier<const GameInfo&> quickCompileConfigDidChangeNotifier;

  GameManager(
    std::unique_ptr<fs::WritableFileSystem> configFs, std::vector<GameInfo> gameInfos);

  GameManager(GameManager&&) noexcept;
  GameManager& operator=(GameManager&&) noexcept;

  ~GameManager();

  const std::vector<GameInfo>& gameInfos() const;

  const GameInfo* gameInfo(std::string_view gameName) const;
  GameInfo* gameInfo(std::string_view gameName);

  Result<void> updateCompilationConfig(
    std::string_view gameName, CompilationConfig compilationConfig, Logger& logger);

  Result<void> updateGameEngineConfig(
    std::string_view gameName, GameEngineConfig gameEngineConfig, Logger& logger);

  Result<void> updateLightPresetConfig(
    std::string_view gameName, LightPresetConfig lightPresetConfig, Logger& logger);

  Result<void> updateMaterialKeywordConfig(
    std::string_view gameName,
    MaterialKeywordConfig materialKeywordConfig,
    Logger& logger);

  Result<std::filesystem::path> ensureMaterialKeywordsFile(
    std::string_view gameName, Logger& logger);

  Result<void> reloadMaterialKeywordConfig(std::string_view gameName);

  Result<void> updateQuickCompileConfig(
    std::string_view gameName, QuickCompileConfig quickCompileConfig, Logger& logger);
};


Result<kdl::multi_value<GameManager, std::map<std::filesystem::path, std::string>>>
initializeGameManager(
  const std::vector<std::filesystem::path>& gameConfigSearchDirs,
  const std::filesystem::path& userGameDir);

} // namespace mdl
} // namespace tb

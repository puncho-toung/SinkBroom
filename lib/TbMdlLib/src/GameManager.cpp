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

#include "mdl/GameManager.h"

#include "base/Logger.h"
#include "fs/DiskFileSystem.h"
#include "fs/DiskIO.h"
#include "fs/PathInfo.h"
#include "fs/TraversalMode.h"
#include "fs/VirtualFileSystem.h"
#include "mdl/GameInfo.h"
#include "mdl/LightPresets.h"
#include "mdl/MaterialKeywords.h"
#include "mdl/ParseCompilationConfig.h"
#include "mdl/ParseGameConfig.h"
#include "mdl/ParseGameEngineConfig.h"
#include "mdl/QuickCompileConfig.h"

#include "kd/const_overload.h"
#include "kd/path_utils.h"
#include "kd/result_fold.h"
#include "kd/string_compare_natural.h"

#include <algorithm>
#include <iostream>
#include <sstream>
#include <tuple>

namespace tb::mdl
{
namespace
{

const auto gameConfigFilename = "GameConfig.cfg";
const auto compilationConfigFilename = "CompilationProfiles.cfg";
const auto gameEngineConfigFilename = "GameEngineProfiles.cfg";
const auto lightPresetsFilename = "LightPresets.cfg";
const auto materialKeywordsFilename = "MaterialKeywords.cfg";
const auto quickCompileConfigFilename = "QuickCompileConfig.cfg";

struct LoadConfigError
{
  std::filesystem::path path;
  std::string msg;
};

template <typename Value>
using LoadConfigResult = kdl::result<Value, LoadConfigError>;

template <typename Config>
auto toLoadConfigResult(const auto& path)
{
  return kdl::or_else([=](auto e) {
    return LoadConfigResult<Config>{LoadConfigError{
      path,
      std::move(e.msg),
    }};
  });
}

Result<std::unique_ptr<fs::WritableVirtualFileSystem>> createFileSystem(
  const std::vector<std::filesystem::path>& gameConfigSearchDirs,
  const std::filesystem::path& userGameDir)
{
  auto virtualFs = fs::VirtualFileSystem{};

  // All of the current search paths from highest to lowest priority
  for (auto it = gameConfigSearchDirs.rbegin(); it != gameConfigSearchDirs.rend(); ++it)
  {
    const auto path = *it;
    virtualFs.mount({}, std::make_unique<fs::DiskFileSystem>(path));
  }

  return fs::Disk::createDirectory(userGameDir) | kdl::transform([&](auto) {
           return std::make_unique<fs::WritableVirtualFileSystem>(
             std::move(virtualFs),
             std::make_unique<fs::WritableDiskFileSystem>(userGameDir));
         });
}

Result<void> migrateConfigFiles(
  fs::FileSystem& fs, const std::filesystem::path& userGameDir, const GameConfig& config)
{
  const auto legacyDir = userGameDir / config.name;
  const auto newDir = userGameDir / config.configFileFolder();

  if (fs::Disk::pathInfo(legacyDir) == fs::PathInfo::Directory)
  {
    switch (fs::Disk::pathInfo(newDir))
    {
    case fs::PathInfo::File:
      return Error{"User config folder for '" + config.name + "' is a file"};
    case fs::PathInfo::Directory:
      break;
    case fs::PathInfo::Unknown:
      return fs::Disk::renameDirectory(legacyDir, newDir)
             | kdl::transform([&]() { std::ignore = fs.reload(); });
    }
  }
  return Result<void>{};
}

LoadConfigResult<void> loadCompilationConfig(const fs::FileSystem& fs, GameInfo& gameInfo)
{
  const auto path = gameInfo.gameConfig.configFileFolder() / compilationConfigFilename;
  if (fs.pathInfo(path) == fs::PathInfo::File)
  {
    return fs.openFile(path) | kdl::and_then([&](auto profilesFile) {
             auto reader = profilesFile->reader().buffer();
             return parseCompilationConfig(reader.stringView());
           })
           | toLoadConfigResult<CompilationConfig>(path)
           | kdl::transform([&](auto compilationConfig) {
               gameInfo.compilationConfig = std::move(compilationConfig);
             })
           | kdl::if_error(
             [&](const auto&) { gameInfo.compilationConfigParseFailed = true; });
  }

  return LoadConfigResult<void>{};
}

LoadConfigResult<void> loadGameEngineConfig(const fs::FileSystem& fs, GameInfo& gameInfo)
{
  const auto path = gameInfo.gameConfig.configFileFolder() / gameEngineConfigFilename;
  if (fs.pathInfo(path) == fs::PathInfo::File)
  {
    return fs.openFile(path) | kdl::and_then([&](auto profilesFile) {
             auto reader = profilesFile->reader().buffer();
             return parseGameEngineConfig(reader.stringView());
           })
           | toLoadConfigResult<GameEngineConfig>(path)
           | kdl::transform([&](auto gameEngineConfig) {
               gameInfo.gameEngineConfig = std::move(gameEngineConfig);
             })
           | kdl::if_error(
             [&](const auto&) { gameInfo.gameEngineConfigParseFailed = true; });
  }

  return LoadConfigResult<void>{};
}

LoadConfigResult<void> loadLightPresetConfig(
  const fs::FileSystem& fs, GameInfo& gameInfo)
{
  const auto path = gameInfo.gameConfig.configFileFolder() / lightPresetsFilename;
  if (fs.pathInfo(path) == fs::PathInfo::File)
  {
    return fs.openFile(path) | kdl::and_then([&](auto presetsFile) {
             auto reader = presetsFile->reader().buffer();
             return parseLightPresetConfig(reader.stringView());
           })
           | toLoadConfigResult<LightPresetConfig>(path)
           | kdl::transform([&](auto lightPresetConfig) {
               gameInfo.lightPresetConfig = std::move(lightPresetConfig);
             })
           | kdl::if_error(
             [&](const auto&) { gameInfo.lightPresetConfigParseFailed = true; });
  }

  return LoadConfigResult<void>{};
}

LoadConfigResult<void> loadMaterialKeywordConfig(
  const fs::FileSystem& fs, GameInfo& gameInfo)
{
  const auto path = gameInfo.gameConfig.configFileFolder() / materialKeywordsFilename;
  if (fs.pathInfo(path) == fs::PathInfo::File)
  {
    return fs.openFile(path) | kdl::and_then([&](auto keywordsFile) {
             auto reader = keywordsFile->reader().buffer();
             return parseMaterialKeywordConfig(reader.stringView());
           })
           | toLoadConfigResult<MaterialKeywordConfig>(path)
           | kdl::transform([&](auto materialKeywordConfig) {
               gameInfo.materialKeywordConfig = std::move(materialKeywordConfig);
             })
           | kdl::if_error(
             [&](const auto&) { gameInfo.materialKeywordConfigParseFailed = true; });
  }

  return LoadConfigResult<void>{};
}

LoadConfigResult<void> loadQuickCompileConfig(
  const fs::FileSystem& fs, GameInfo& gameInfo)
{
  const auto path = gameInfo.gameConfig.configFileFolder() / quickCompileConfigFilename;
  if (fs.pathInfo(path) == fs::PathInfo::File)
  {
    return fs.openFile(path) | kdl::and_then([&](auto configFile) {
             auto reader = configFile->reader().buffer();
             return parseQuickCompileConfig(reader.stringView());
           })
           | toLoadConfigResult<QuickCompileConfig>(path)
           | kdl::transform([&](auto quickCompileConfig) {
               gameInfo.quickCompileConfig = std::move(quickCompileConfig);
             })
           | kdl::if_error(
             [&](const auto&) { gameInfo.quickCompileConfigParseFailed = true; });
  }

  return LoadConfigResult<void>{};
}

Result<GameConfig> loadGameConfig(
  fs::FileSystem& fs,
  const std::filesystem::path& userGameDir,
  const std::filesystem::path& path)
{
  return fs.openFile(path).join(fs.makeAbsolute(path))
         | kdl::and_then([&](auto configFile, auto absolutePath) {
             auto reader = configFile->reader().buffer();
             return parseGameConfig(reader.stringView(), absolutePath);
           })
         | kdl::transform([&](auto config) {
             migrateConfigFiles(fs, userGameDir, config)
               | kdl::transform_error([&](auto e) {
                   std::cerr << "Could not migrate user config files: '" << e.msg << "\n";
                 });
             return config;
           });
}

LoadConfigResult<GameInfo> loadGameInfo(
  fs::FileSystem& fs,
  const std::filesystem::path& userGameDir,
  const std::filesystem::path& path,
  std::map<std::filesystem::path, std::string>& warnings)
{
  const auto saveWarning = [&](LoadConfigError e) {
    warnings.emplace(std::move(e.path), std::move(e.msg));
  };

  return loadGameConfig(fs, userGameDir, path) | kdl::transform([&](auto gameConfig) {
           auto gameInfo = makeGameInfo(std::move(gameConfig));

           loadCompilationConfig(fs, gameInfo) | kdl::transform_error(saveWarning);
           loadGameEngineConfig(fs, gameInfo) | kdl::transform_error(saveWarning);
           loadLightPresetConfig(fs, gameInfo) | kdl::transform_error(saveWarning);
           loadMaterialKeywordConfig(fs, gameInfo) | kdl::transform_error(saveWarning);
           loadQuickCompileConfig(fs, gameInfo) | kdl::transform_error(saveWarning);

           return gameInfo;
         })
         | toLoadConfigResult<GameInfo>(path);
}

Result<std::vector<GameInfo>> loadGameInfos(
  fs::FileSystem& fs,
  const std::filesystem::path& userGameDir,
  std::map<std::filesystem::path, std::string>& warnings)
{
  return fs.find(
           {},
           fs::TraversalMode::Recursive,
           fs::makeFilenamePathMatcher(gameConfigFilename))
         | kdl::transform([&](auto configFiles) {
             auto [gameInfos, errors] =
               configFiles | std::views::transform([&](const auto& configFilePath) {
                 return loadGameInfo(fs, userGameDir, configFilePath, warnings);
               })
               | kdl::collect();

             for (auto error : errors)
             {
               warnings.emplace(std::move(error.path), std::move(error.msg));
             }

             return std::move(gameInfos);
           });
}

void backupFile(
  fs::WritableFileSystem& fs,
  const std::filesystem::path& profilesPath,
  bool& parseFailed,
  Logger& logger)
{
  if (parseFailed)
  {
    const auto backupPath = kdl::path_add_extension(profilesPath, ".bak");
    fs.copyFile(profilesPath, backupPath) | kdl::and_then([&]() {
      return fs.makeAbsolute(profilesPath).join(fs.makeAbsolute(backupPath))
             | kdl::transform([&](auto absProfilesPath, auto absBackupPath) {
                 logger.warn() << "Backed up malformed config file " << absProfilesPath
                               << " to " << absBackupPath;
               });
    }) | kdl::transform_error([&](auto) {
      logger.error() << "Could not back up malformed config file";
    });

    parseFailed = false;
  }
}

template <typename Config>
Result<bool> writeConfig(
  fs::WritableFileSystem& fs,
  GameInfo& gameInfo,
  Config GameInfo::*configField,
  bool GameInfo::*parseFailedField,
  Config newConfig,
  const std::filesystem::path& filename,
  const std::string_view configLabel,
  Logger& logger)
{
  auto& currentConfig = gameInfo.*configField;
  auto& parseFailed = gameInfo.*parseFailedField;

  if (!parseFailed && currentConfig == newConfig)
  {
    // NOTE: this is not just an optimization, but important for ensuring that
    // we don't clobber data saved by a newer version of TB, unless we actually
    // make changes to the config in this version of TB (see:
    // https://github.com/TrenchBroom/TrenchBroom/issues/3424)
    logger.debug() << "Skipping writing unchanged " << configLabel << " for "
                   << gameInfo.gameConfig.name;
    return false;
  }

  const auto profilesPath = gameInfo.gameConfig.configFileFolder() / filename;
  backupFile(fs, profilesPath, parseFailed, logger);

  return fs.createDirectory(profilesPath.parent_path()) | kdl::and_then([&](auto) {
           auto stream = std::stringstream{};
           stream << toValue(newConfig) << "\n";
           return fs.createFileAtomic(profilesPath, stream.str());
         })
         | kdl::transform([&]() {
             currentConfig = std::move(newConfig);
             logger.debug() << "Wrote " << configLabel << " to " << profilesPath;
             return true;
           });
}

Result<bool> writeCompilationConfig(
  fs::WritableFileSystem& fs,
  GameInfo& gameInfo,
  CompilationConfig compilationConfig,
  Logger& logger)
{
  return writeConfig(
    fs,
    gameInfo,
    &GameInfo::compilationConfig,
    &GameInfo::compilationConfigParseFailed,
    std::move(compilationConfig),
    compilationConfigFilename,
    "compilation config",
    logger);
}

// Returns whether gameInfo.gameEngineConfig was actually updated (false if the write
// was skipped because the config was unchanged), so callers can gate a notifier on it.
Result<bool> writeGameEngineConfig(
  fs::WritableFileSystem& fs,
  GameInfo& gameInfo,
  GameEngineConfig gameEngineConfig,
  Logger& logger)
{
  return writeConfig(
    fs,
    gameInfo,
    &GameInfo::gameEngineConfig,
    &GameInfo::gameEngineConfigParseFailed,
    std::move(gameEngineConfig),
    gameEngineConfigFilename,
    "game engine config",
    logger);
}

Result<bool> writeLightPresetConfig(
  fs::WritableFileSystem& fs,
  GameInfo& gameInfo,
  LightPresetConfig lightPresetConfig,
  Logger& logger)
{
  return writeConfig(
    fs,
    gameInfo,
    &GameInfo::lightPresetConfig,
    &GameInfo::lightPresetConfigParseFailed,
    std::move(lightPresetConfig),
    lightPresetsFilename,
    "light preset config",
    logger);
}

Result<bool> writeMaterialKeywordConfig(
  fs::WritableFileSystem& fs,
  GameInfo& gameInfo,
  MaterialKeywordConfig materialKeywordConfig,
  Logger& logger)
{
  if (
    !gameInfo.materialKeywordConfigParseFailed
    && gameInfo.materialKeywordConfig == materialKeywordConfig)
  {
    logger.debug() << "Skipping writing unchanged material keyword config for "
                   << gameInfo.gameConfig.name;
    return false;
  }

  const auto configPath =
    gameInfo.gameConfig.configFileFolder() / materialKeywordsFilename;
  backupFile(fs, configPath, gameInfo.materialKeywordConfigParseFailed, logger);

  return fs.createDirectory(configPath.parent_path()) | kdl::and_then([&](auto) {
           return fs.createFileAtomic(
             configPath, serializeMaterialKeywordConfig(materialKeywordConfig));
         })
         | kdl::transform([&]() {
             gameInfo.materialKeywordConfig = std::move(materialKeywordConfig);
             logger.debug() << "Wrote material keyword config to " << configPath;
             return true;
           });
}

Result<bool> writeQuickCompileConfig(
  fs::WritableFileSystem& fs,
  GameInfo& gameInfo,
  QuickCompileConfig quickCompileConfig,
  Logger& logger)
{
  return writeConfig(
    fs,
    gameInfo,
    &GameInfo::quickCompileConfig,
    &GameInfo::quickCompileConfigParseFailed,
    std::move(quickCompileConfig),
    quickCompileConfigFilename,
    "quick compile config",
    logger);
}

} // namespace

GameManager::GameManager(
  std::unique_ptr<fs::WritableFileSystem> configFs, std::vector<GameInfo> gameInfos)
  : m_configFs{std::move(configFs)}
  , m_gameInfos{std::move(gameInfos)}
{
  std::ranges::sort(
    m_gameInfos, kdl::ci::string_less_natural{}, [](const auto& gameInfo) {
      return gameInfo.gameConfig.name;
    });
}

GameManager::GameManager(GameManager&&) noexcept = default;
GameManager& GameManager::operator=(GameManager&&) noexcept = default;
GameManager::~GameManager() = default;

const std::vector<GameInfo>& GameManager::gameInfos() const
{
  return m_gameInfos;
}

const GameInfo* GameManager::gameInfo(const std::string_view gameName) const
{
  if (const auto iGameInfo = std::ranges::find_if(
        m_gameInfos,
        [&](const auto& gameInfo) { return gameInfo.gameConfig.name == gameName; });
      iGameInfo != m_gameInfos.end())
  {
    return &*iGameInfo;
  }
  return nullptr;
}

GameInfo* GameManager::gameInfo(const std::string_view gameName)
{
  return KDL_CONST_OVERLOAD(gameInfo(gameName));
}

Result<void> GameManager::updateCompilationConfig(
  const std::string_view gameName, CompilationConfig compilationConfig, Logger& logger)
{
  if (auto* info = gameInfo(gameName))
  {
    return writeCompilationConfig(
             *m_configFs, *info, std::move(compilationConfig), logger)
           | kdl::transform([&](const auto changed) {
               if (changed)
               {
                 compilationConfigDidChangeNotifier(*info);
               }
             });
  }
  return Error{fmt::format("Unknown game: {}", gameName)};
}

Result<void> GameManager::updateGameEngineConfig(
  const std::string_view gameName, GameEngineConfig gameEngineConfig, Logger& logger)
{
  if (auto* info = gameInfo(gameName))
  {
    return writeGameEngineConfig(*m_configFs, *info, std::move(gameEngineConfig), logger)
           | kdl::transform([&](const auto changed) {
               if (changed)
               {
                 gameEngineConfigDidChangeNotifier(*info);
               }
             });
  }
  return Error{fmt::format("Unknown game: {}", gameName)};
}

Result<void> GameManager::updateLightPresetConfig(
  const std::string_view gameName, LightPresetConfig lightPresetConfig, Logger& logger)
{
  if (auto* info = gameInfo(gameName))
  {
    return writeLightPresetConfig(
             *m_configFs, *info, std::move(lightPresetConfig), logger)
           | kdl::transform([&](const auto changed) {
               if (changed)
               {
                 lightPresetConfigDidChangeNotifier(*info);
               }
             });
  }
  return Error{fmt::format("Unknown game: {}", gameName)};
}

Result<void> GameManager::updateMaterialKeywordConfig(
  const std::string_view gameName,
  MaterialKeywordConfig materialKeywordConfig,
  Logger& logger)
{
  if (auto* info = gameInfo(gameName))
  {
    return writeMaterialKeywordConfig(
             *m_configFs, *info, std::move(materialKeywordConfig), logger)
           | kdl::transform([&](const auto changed) {
               if (changed)
               {
                 materialKeywordConfigDidChangeNotifier(*info);
               }
             });
  }
  return Error{fmt::format("Unknown game: {}", gameName)};
}

Result<std::filesystem::path> GameManager::ensureMaterialKeywordsFile(
  const std::string_view gameName, Logger& logger)
{
  if (auto* info = gameInfo(gameName))
  {
    const auto relPath = info->gameConfig.configFileFolder() / materialKeywordsFilename;
    if (m_configFs->pathInfo(relPath) != fs::PathInfo::File)
    {
      return m_configFs->createDirectory(relPath.parent_path())
             | kdl::and_then([&](auto) {
                 return m_configFs->createFileAtomic(
                   relPath,
                   serializeMaterialKeywordConfig(defaultMaterialKeywordConfig()));
               })
             | kdl::and_then([&]() {
                 logger.debug() << "Created default material keyword config at " << relPath;
                 return m_configFs->makeAbsolute(relPath);
               });
    }
    return m_configFs->makeAbsolute(relPath);
  }
  return Error{fmt::format("Unknown game: {}", gameName)};
}

Result<void> GameManager::reloadMaterialKeywordConfig(const std::string_view gameName)
{
  if (auto* info = gameInfo(gameName))
  {
    std::ignore = m_configFs->reload();
    info->materialKeywordConfig = defaultMaterialKeywordConfig();
    info->materialKeywordConfigParseFailed = false;
    auto loadRes = loadMaterialKeywordConfig(*m_configFs, *info);
    materialKeywordConfigDidChangeNotifier(*info);
    return std::move(loadRes)
           | kdl::or_else([](auto e) -> Result<void> { return Error{std::move(e.msg)}; });
  }
  return Error{fmt::format("Unknown game: {}", gameName)};
}

Result<void> GameManager::updateQuickCompileConfig(
  const std::string_view gameName, QuickCompileConfig quickCompileConfig, Logger& logger)
{
  if (auto* info = gameInfo(gameName))
  {
    return writeQuickCompileConfig(
             *m_configFs, *info, std::move(quickCompileConfig), logger)
           | kdl::transform([&](const auto changed) {
               if (changed)
               {
                 quickCompileConfigDidChangeNotifier(*info);
               }
             });
  }
  return Error{fmt::format("Unknown game: {}", gameName)};
}

Result<kdl::multi_value<GameManager, std::map<std::filesystem::path, std::string>>>
initializeGameManager(
  const std::vector<std::filesystem::path>& gameConfigSearchDirs,
  const std::filesystem::path& userGameDir)
{
  return createFileSystem(gameConfigSearchDirs, userGameDir)
         | kdl::and_then([&](auto fs) {
             auto warnings = std::map<std::filesystem::path, std::string>{};
             return loadGameInfos(*fs, userGameDir, warnings)
                    | kdl::transform([&](auto gameInfos) {
                        return kdl::multi_value{
                          GameManager{std::move(fs), std::move(gameInfos)},
                          std::move(warnings)};
                      });
           });
}

} // namespace tb::mdl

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

#include "base/Preference.h"
#include "mdl/CompilationConfig.h"
#include "mdl/GameConfig.h"
#include "mdl/GameEngineConfig.h"
#include "mdl/LightPresets.h"
#include "mdl/MaterialKeywords.h"
#include "mdl/QuickCompileConfig.h"

#include "kd/reflection_decl.h"

#include <filesystem>

namespace tb::mdl
{

struct GameInfo
{
  GameConfig gameConfig;

  Preference<std::filesystem::path> gamePathPreference;
  Preference<std::filesystem::path> defaultEnginePathPreference;
  // the per-user prefab library root, empty when the user has not set one
  Preference<std::filesystem::path> prefabPathPreference;
  // the per-user hotspot sheet library root, empty when the user has not set one
  Preference<std::filesystem::path> hotspotPathPreference;

  CompilationConfig compilationConfig = {};
  GameEngineConfig gameEngineConfig = {};
  LightPresetConfig lightPresetConfig = defaultLightPresetConfig();
  MaterialKeywordConfig materialKeywordConfig = defaultMaterialKeywordConfig();
  QuickCompileConfig quickCompileConfig = {};
  bool compilationConfigParseFailed = false;
  bool gameEngineConfigParseFailed = false;
  bool lightPresetConfigParseFailed = false;
  bool materialKeywordConfigParseFailed = false;
  bool quickCompileConfigParseFailed = false;

  kdl_reflect_decl(
    GameInfo,
    gameConfig,
    gamePathPreference,
    defaultEnginePathPreference,
    prefabPathPreference,
    hotspotPathPreference,
    compilationConfig,
    gameEngineConfig,
    lightPresetConfig,
    materialKeywordConfig,
    quickCompileConfig,
    compilationConfigParseFailed,
    gameEngineConfigParseFailed,
    lightPresetConfigParseFailed,
    materialKeywordConfigParseFailed,
    quickCompileConfigParseFailed);
};

GameInfo makeGameInfo(GameConfig gameConfig);

} // namespace tb::mdl

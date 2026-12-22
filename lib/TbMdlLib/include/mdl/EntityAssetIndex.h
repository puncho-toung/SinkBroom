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

#include "mdl/DeclTextDocument.h"
#include "mdl/EntityBlueprint.h"

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tb::fs
{
class FileSystem;
}

namespace tb::mdl
{

struct AssetEntry
{
  std::string name;
  std::string source;
  std::string detail;

  bool operator==(const AssetEntry&) const = default;
};

struct AssetIndexOptions
{
  std::vector<std::string> materialNames;
  std::vector<std::string> extraSpawnClasses;
};

struct AssetIndexProgress
{
  std::atomic<bool> cancelled{false};
  std::atomic<size_t> filesScanned{0};
  std::atomic<size_t> filesTotal{0};
};

class EntityAssetIndex
{
private:
  std::unordered_map<EntityAssetKind, std::vector<AssetEntry>> m_entries;
  std::unordered_map<std::string, Doom3EntityDef> m_entityDefs;
  std::unordered_map<std::string, Doom3ModelDef> m_modelDefs;
  std::unordered_map<std::string, Doom3ScriptObject> m_scriptObjects;

public:
  EntityAssetIndex() = default;

  void addEntry(EntityAssetKind kind, AssetEntry entry);
  void addEntityDef(Doom3EntityDef def);
  void addModelDef(Doom3ModelDef def);
  void addScriptObject(Doom3ScriptObject obj);
  void finalize();

  const std::vector<AssetEntry>& entries(EntityAssetKind kind) const;

  std::vector<const AssetEntry*> search(
    EntityAssetKind kind, std::string_view query, size_t maxResults = 200) const;

  bool contains(EntityAssetKind kind, std::string_view name) const;

  const Doom3EntityDef* findEntityDef(std::string_view name) const;
  const Doom3ModelDef* findModelDef(std::string_view name) const;
  const Doom3ScriptObject* findScriptObject(std::string_view name) const;

  /** Returns all animation names declared on `modelName` and its inherited model chain
   * (cycle-safe). */
  std::vector<std::string> animationsForModel(std::string_view modelName) const;
};

/** Scans the mounted game/mod filesystem for defs, sounds, particles, fx, skins, af,
 * guis, models, scripts, and mines existing entityDef key values so assets packaged in
 * `.resources` are still offered in dropdowns. */
EntityAssetIndex buildEntityAssetIndex(
  const fs::FileSystem& fileSystem,
  const AssetIndexOptions& options = {},
  AssetIndexProgress* progress = nullptr);

/** Resolves a model key (either a direct model file path or a `model` decl name) to a
 * previewable model file path in `fileSystem`. */
std::optional<std::filesystem::path> resolvePreviewModelPath(
  const EntityAssetIndex& index,
  const fs::FileSystem& fileSystem,
  std::string_view modelKeyOrPath);

} // namespace tb::mdl

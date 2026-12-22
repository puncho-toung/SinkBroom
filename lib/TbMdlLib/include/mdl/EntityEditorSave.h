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

#include "base/Color.h"
#include "base/Result.h"
#include "mdl/EntityAssetIndex.h"
#include "mdl/EntityBlueprint.h"
#include "mdl/EntityCapabilityCatalog.h"
#include "mdl/EntityCodeGenerator.h"
#include "mdl/EntityEditorPaths.h"
#include "mdl/EntityFgdCollection.h"
#include "mdl/ScriptIncludeRegistry.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace tb::mdl
{

enum class PlannedFileRole
{
  Script,
  Def,
  ScriptAggregator,
  ScriptEntry,
  Fgd,
};

struct PlannedFileWrite
{
  PlannedFileRole role = PlannedFileRole::Fgd;
  std::filesystem::path path;
  std::optional<std::string> expectedOriginalContent;
  std::string newContent;
  bool createBackup = true;
};

struct EntitySaveRequest
{
  EntityBlueprint blueprint;
  std::filesystem::path targetFgdPath;
  CollectionOrigin targetFgdOrigin = CollectionOrigin::User;
  EntityEditorPaths paths;

  const EntityCapabilityCatalog* catalog = nullptr;
  const EntityAssetIndex* assetIndex = nullptr;
  const EntityFgdCollection* collection = nullptr;
  Color defaultColor = RgbaF{0.6f, 0.6f, 0.6f, 1.0f};

  bool writeDef = true;
  bool writeScript = true;
  ScriptRegistration scriptRegistration = ScriptRegistration::ModMain;
  std::string scriptAggregatorRelPath = "script/sinkbroom_custom.script";
  bool allowOverwriteDefInSameFile = true;

  /** Optional file reader override for pure in-memory testing; if empty, reads disk. */
  ReadTextFileFn readFile;
};

struct EntitySavePlan
{
  std::vector<PlannedFileWrite> writes;
  std::vector<CodeProblem> warnings;
  std::string summary;
};

struct EntitySaveReport
{
  std::vector<std::filesystem::path> writtenFiles;
  std::vector<std::filesystem::path> backupFiles;
};

/** Pure planner: splices FGD / `.def` / `.script` / aggregator / entry files in memory,
 * validates the spliced FGD via FgdParser and script balance via checkScriptBalance, and
 * returns an ordered write plan `[Script, Def, ScriptAggregator, ScriptEntry, Fgd]`. */
Result<EntitySavePlan> planEntitySave(const EntitySaveRequest& request);

/** Commits a save plan atomically: checks for concurrent external edits, backs up each
 * existing file once to `<file>.sbbak`, writes via sibling temp file + atomic replace,
 * and rolls back previously written files if any write fails. */
Result<EntitySaveReport> commitEntitySave(const EntitySavePlan& plan);

} // namespace tb::mdl

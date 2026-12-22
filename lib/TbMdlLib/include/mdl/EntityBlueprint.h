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

#include "vm/bbox.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tb::mdl
{

enum class BlueprintClassKind
{
  Point,
  Solid,
  Base,
};

enum class BlueprintValueType
{
  String,
  Integer,
  Float,
  Boolean,
  Choices,
  Flags,
  TargetSource,
  TargetDestination,
  Color1,
  Color255,
  Origin,
  Raw,
};

enum class EntityAssetKind
{
  None,
  Model,
  Material,
  Sound,
  Particle,
  Fx,
  Skin,
  Ragdoll,
  Gui,
  EntityDef,
  Aas,
  ScriptObject,
  SpawnClass,
  Animation,
};

enum class ScriptMode
{
  Inherit,
  Generated,
  Custom,
};

struct BlueprintChoice
{
  std::string value;
  std::string label;

  bool operator==(const BlueprintChoice&) const = default;
};

struct BlueprintFlag
{
  int value = 0;
  std::string label;
  bool defaultOn = false;

  bool operator==(const BlueprintFlag&) const = default;
};

struct BlueprintProperty
{
  std::string key;
  BlueprintValueType type = BlueprintValueType::String;
  std::string rawType;
  std::string description;
  std::optional<std::string> defaultValue;
  bool readOnly = false;
  std::vector<BlueprintChoice> choices;
  std::vector<BlueprintFlag> flags;
  std::string owner;

  bool operator==(const BlueprintProperty&) const = default;
};

struct BlueprintHeaderAttribute
{
  std::string name;
  std::string rawArguments;

  bool operator==(const BlueprintHeaderAttribute&) const = default;
};

struct BlueprintScript
{
  ScriptMode mode = ScriptMode::Inherit;
  std::string objectName;
  std::string baseObject = "monster_base";
  std::string customText;

  bool operator==(const BlueprintScript&) const = default;
};

struct EntityBlueprint
{
  BlueprintClassKind kind = BlueprintClassKind::Point;
  std::string name;
  std::vector<std::string> bases;
  std::string description;
  std::optional<Color> color;
  std::optional<vm::bbox3d> size;
  std::optional<std::string> modelExpression;
  std::vector<BlueprintHeaderAttribute> extraHeaderAttributes;
  std::vector<BlueprintProperty> properties;
  std::vector<std::pair<std::string, std::string>> defOnlyKeyValues;
  std::vector<std::string> capabilities;
  BlueprintScript script;
  std::string defFile;
  std::string scriptFile;

  bool operator==(const EntityBlueprint&) const = default;
};

/** Returns the prefix group name for an entity class name (e.g. "monster" for
 * "monster_zombie_fat", or "" if no underscore prefix). */
std::string entityGroupName(std::string_view className);

/** Returns the capitalized display name for an entity group (or "Misc" if empty). */
std::string entityGroupDisplayName(std::string_view groupName);

/** Validates an entity class name for idTech 4 / FGD compatibility.
 * Returns an error message on failure, or std::nullopt when valid. */
std::optional<std::string> validateEntityName(std::string_view name);

/** Classifies an entity property key into the asset kind its value references. */
EntityAssetKind assetKindForKey(std::string_view key);

std::string_view blueprintClassKindToString(BlueprintClassKind kind);
std::string_view blueprintValueTypeToString(BlueprintValueType type);
std::string_view entityAssetKindToString(EntityAssetKind kind);
std::string_view scriptModeToString(ScriptMode mode);

const BlueprintProperty* findProperty(const EntityBlueprint& bp, std::string_view key);
BlueprintProperty* findProperty(EntityBlueprint& bp, std::string_view key);
std::optional<std::string> findDefOnlyValue(
  const EntityBlueprint& bp, std::string_view key);

} // namespace tb::mdl

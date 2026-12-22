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

#include "mdl/EntityBlueprint.h"

#include "kd/string_compare.h"
#include "kd/string_format.h"

#include <algorithm>
#include <cctype>

namespace tb::mdl
{
namespace
{

bool isAsciiAlpha(const char c)
{
  const auto uc = static_cast<unsigned char>(c);
  return (uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z');
}

bool isAsciiDigit(const char c)
{
  const auto uc = static_cast<unsigned char>(c);
  return uc >= '0' && uc <= '9';
}

bool isAllDigits(const std::string_view sv)
{
  if (sv.empty())
  {
    return false;
  }
  return std::ranges::all_of(sv, isAsciiDigit);
}

} // namespace

std::string entityGroupName(const std::string_view className)
{
  const auto underscore = className.find('_');
  if (underscore != std::string_view::npos && underscore > 0u)
  {
    return std::string{className.substr(0u, underscore)};
  }
  return {};
}

std::string entityGroupDisplayName(const std::string_view groupName)
{
  return !groupName.empty() ? kdl::str_capitalize(std::string{groupName}) : "Misc";
}

std::optional<std::string> validateEntityName(const std::string_view name)
{
  if (name.empty())
  {
    return "Entity class name cannot be empty.";
  }
  if (name.size() > 128u)
  {
    return "Entity class name is too long (maximum 128 characters).";
  }
  if (!isAsciiAlpha(name.front()) && name.front() != '_')
  {
    return "Entity class name must start with a letter or underscore.";
  }
  for (const char c : name)
  {
    if (!isAsciiAlpha(c) && !isAsciiDigit(c) && c != '_' && c != '-' && c != '.')
    {
      return "Entity class name may only contain letters, digits, '_', '-', and '.'.";
    }
  }
  return std::nullopt;
}

EntityAssetKind assetKindForKey(const std::string_view key)
{
  if (key.empty())
  {
    return EntityAssetKind::None;
  }

  const auto lower = kdl::str_to_lower(key);

  if (lower == "model" || lower == "proxymodel" || lower.starts_with("model_"))
  {
    return EntityAssetKind::Model;
  }
  if (
    lower == "texture" || lower == "inv_icon" || lower.starts_with("mtr_")
    || lower.starts_with("mat_"))
  {
    return EntityAssetKind::Material;
  }
  if (lower == "s_shader" || lower.starts_with("snd_"))
  {
    return EntityAssetKind::Sound;
  }
  if (lower.starts_with("smoke"))
  {
    return EntityAssetKind::Particle;
  }
  if (lower.starts_with("fx_"))
  {
    return EntityAssetKind::Fx;
  }
  if (lower == "skin" || lower.starts_with("skin_"))
  {
    return EntityAssetKind::Skin;
  }
  if (lower == "ragdoll" || lower == "articulatedfigure")
  {
    return EntityAssetKind::Ragdoll;
  }
  if (lower == "gui" || (lower.starts_with("gui") && isAllDigits(std::string_view{lower}.substr(3u))))
  {
    return EntityAssetKind::Gui;
  }
  if (lower == "inherit" || lower.starts_with("def_"))
  {
    return EntityAssetKind::EntityDef;
  }
  if (lower == "use_aas")
  {
    return EntityAssetKind::Aas;
  }
  if (lower == "scriptobject")
  {
    return EntityAssetKind::ScriptObject;
  }
  if (lower == "spawnclass")
  {
    return EntityAssetKind::SpawnClass;
  }
  if (lower == "anim" || lower.starts_with("anim"))
  {
    return EntityAssetKind::Animation;
  }

  return EntityAssetKind::None;
}

std::string_view blueprintClassKindToString(const BlueprintClassKind kind)
{
  switch (kind)
  {
  case BlueprintClassKind::Point:
    return "point";
  case BlueprintClassKind::Solid:
    return "solid";
  case BlueprintClassKind::Base:
    return "base";
  }
  return "point";
}

std::string_view blueprintValueTypeToString(const BlueprintValueType type)
{
  switch (type)
  {
  case BlueprintValueType::String:
    return "string";
  case BlueprintValueType::Integer:
    return "integer";
  case BlueprintValueType::Float:
    return "float";
  case BlueprintValueType::Boolean:
    return "boolean";
  case BlueprintValueType::Choices:
    return "choices";
  case BlueprintValueType::Flags:
    return "flags";
  case BlueprintValueType::TargetSource:
    return "target_source";
  case BlueprintValueType::TargetDestination:
    return "target_destination";
  case BlueprintValueType::Color1:
    return "color1";
  case BlueprintValueType::Color255:
    return "color255";
  case BlueprintValueType::Origin:
    return "origin";
  case BlueprintValueType::Raw:
    return "raw";
  }
  return "string";
}

std::string_view entityAssetKindToString(const EntityAssetKind kind)
{
  switch (kind)
  {
  case EntityAssetKind::None:
    return "none";
  case EntityAssetKind::Model:
    return "model";
  case EntityAssetKind::Material:
    return "material";
  case EntityAssetKind::Sound:
    return "sound";
  case EntityAssetKind::Particle:
    return "particle";
  case EntityAssetKind::Fx:
    return "fx";
  case EntityAssetKind::Skin:
    return "skin";
  case EntityAssetKind::Ragdoll:
    return "ragdoll";
  case EntityAssetKind::Gui:
    return "gui";
  case EntityAssetKind::EntityDef:
    return "entityDef";
  case EntityAssetKind::Aas:
    return "aas";
  case EntityAssetKind::ScriptObject:
    return "scriptObject";
  case EntityAssetKind::SpawnClass:
    return "spawnClass";
  case EntityAssetKind::Animation:
    return "animation";
  }
  return "none";
}

std::string_view scriptModeToString(const ScriptMode mode)
{
  switch (mode)
  {
  case ScriptMode::Inherit:
    return "inherit";
  case ScriptMode::Generated:
    return "generated";
  case ScriptMode::Custom:
    return "custom";
  }
  return "inherit";
}

const BlueprintProperty* findProperty(
  const EntityBlueprint& bp, const std::string_view key)
{
  for (const auto& prop : bp.properties)
  {
    if (kdl::ci::str_is_equal(prop.key, key))
    {
      return &prop;
    }
  }
  return nullptr;
}

BlueprintProperty* findProperty(EntityBlueprint& bp, const std::string_view key)
{
  for (auto& prop : bp.properties)
  {
    if (kdl::ci::str_is_equal(prop.key, key))
    {
      return &prop;
    }
  }
  return nullptr;
}

std::optional<std::string> findDefOnlyValue(
  const EntityBlueprint& bp, const std::string_view key)
{
  for (auto it = bp.defOnlyKeyValues.rbegin(); it != bp.defOnlyKeyValues.rend(); ++it)
  {
    if (kdl::ci::str_is_equal(it->first, key))
    {
      return it->second;
    }
  }
  return std::nullopt;
}

} // namespace tb::mdl

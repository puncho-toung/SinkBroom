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

#include "base/Result.h"
#include "mdl/EntityBlueprint.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tb::mdl
{

struct GameConfig;

struct CapabilityKey
{
  std::string key;
  BlueprintValueType type = BlueprintValueType::String;
  std::string defaultValue;
  std::string description;
  bool requiredKey = false;
  bool defOnly = false;

  bool operator==(const CapabilityKey&) const = default;
};

struct CapabilityScript
{
  std::string baseObject;
  std::string moveType;
  std::vector<std::string> requiredAnims;
  std::vector<std::string> fields;
  std::vector<std::string> initLines;
  std::vector<std::string> torsoStates;
  std::vector<std::string> legsStates;
  std::vector<std::string> helperMethods;

  bool operator==(const CapabilityScript&) const = default;
};

struct EntityCapability
{
  std::string id;
  std::string group;
  std::string label;
  std::string description;
  std::vector<std::string> appliesTo;
  std::vector<std::string> conflictsWith;
  std::vector<std::string> dependsOn;
  std::vector<CapabilityKey> keys;
  std::optional<CapabilityScript> script;

  bool operator==(const EntityCapability&) const = default;
};

class EntityCapabilityCatalog
{
private:
  std::vector<EntityCapability> m_capabilities;

public:
  EntityCapabilityCatalog() = default;
  explicit EntityCapabilityCatalog(std::vector<EntityCapability> capabilities);

  static Result<EntityCapabilityCatalog> parse(std::string_view text);
  static Result<EntityCapabilityCatalog> loadForGame(const GameConfig& gameConfig);

  const std::vector<EntityCapability>& capabilities() const;
  const EntityCapability* find(std::string_view id) const;

  bool applies(const EntityCapability& cap, const EntityBlueprint& blueprint) const;

  /** Adds capability `id` (and any missing dependencies, removing conflicts), adding
   * only missing keys tagged with `owner = id`. */
  EntityBlueprint withCapability(
    const EntityBlueprint& blueprint, std::string_view id) const;

  /** Removes capability `id` and any keys where `owner == id` and the value still
   * matches the capability's default. */
  EntityBlueprint withoutCapability(
    const EntityBlueprint& blueprint, std::string_view id) const;

  /** Infers matching capability IDs from an existing blueprint's properties and keys. */
  std::vector<std::string> detect(const EntityBlueprint& blueprint) const;
};

} // namespace tb::mdl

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

#include "mdl/EntityCapabilityCatalog.h"

#include "base/ParserException.h"
#include "el/EvaluationContext.h"
#include "el/Expression.h"
#include "el/ParseExpression.h"
#include "el/Value.h"
#include "mdl/GameConfig.h"

#include "kd/result.h"
#include "kd/string_compare.h"
#include "kd/string_format.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <algorithm>
#include <fstream>
#include <functional>
#include <iterator>
#include <unordered_set>

namespace tb::mdl
{
namespace
{

BlueprintValueType parseValueType(const std::string_view typeName)
{
  if (kdl::ci::str_is_equal(typeName, "integer") || kdl::ci::str_is_equal(typeName, "int"))
  {
    return BlueprintValueType::Integer;
  }
  if (kdl::ci::str_is_equal(typeName, "float"))
  {
    return BlueprintValueType::Float;
  }
  if (
    kdl::ci::str_is_equal(typeName, "boolean") || kdl::ci::str_is_equal(typeName, "bool"))
  {
    return BlueprintValueType::Boolean;
  }
  if (kdl::ci::str_is_equal(typeName, "choices"))
  {
    return BlueprintValueType::Choices;
  }
  if (kdl::ci::str_is_equal(typeName, "flags"))
  {
    return BlueprintValueType::Flags;
  }
  if (kdl::ci::str_is_equal(typeName, "target_source"))
  {
    return BlueprintValueType::TargetSource;
  }
  if (kdl::ci::str_is_equal(typeName, "target_destination"))
  {
    return BlueprintValueType::TargetDestination;
  }
  if (kdl::ci::str_is_equal(typeName, "color1"))
  {
    return BlueprintValueType::Color1;
  }
  if (kdl::ci::str_is_equal(typeName, "color255"))
  {
    return BlueprintValueType::Color255;
  }
  if (kdl::ci::str_is_equal(typeName, "origin"))
  {
    return BlueprintValueType::Origin;
  }
  return BlueprintValueType::String;
}

std::vector<std::string> parseStringArray(
  const el::EvaluationContext& context, const el::Value& value)
{
  auto out = std::vector<std::string>{};
  if (value == el::Value::Null)
  {
    return out;
  }
  for (const auto& item : value.arrayValue(context))
  {
    out.push_back(item.stringValue(context));
  }
  return out;
}

std::string optionalString(
  const el::EvaluationContext& context, const el::Value& obj, const std::string& key)
{
  const auto val = obj.atOrDefault(context, key);
  return val != el::Value::Null ? val.stringValue(context) : std::string{};
}

bool optionalBool(
  const el::EvaluationContext& context,
  const el::Value& obj,
  const std::string& key,
  const bool fallback = false)
{
  const auto val = obj.atOrDefault(context, key);
  return val != el::Value::Null ? val.booleanValue(context) : fallback;
}

Result<EntityCapabilityCatalog> parseCatalogExpression(
  el::EvaluationContext& context, const el::ExpressionNode& expression)
{
  try
  {
    const auto root = expression.evaluate(context);
    const auto versionVal = root.atOrDefault(context, "version");
    if (
      versionVal != el::Value::Null && versionVal.convertibleTo(el::ValueType::Number)
      && versionVal.integerValue(context) != 1)
    {
      return Error{fmt::format(
        "Unsupported EntityCapabilities.cfg version {}",
        versionVal.integerValue(context))};
    }

    auto caps = std::vector<EntityCapability>{};
    const auto capsVal = root.at(context, "capabilities");
    for (const auto& entry : capsVal.arrayValue(context))
    {
      auto cap = EntityCapability{};
      cap.id = entry.at(context, "id").stringValue(context);
      cap.group = optionalString(context, entry, "group");
      cap.label = optionalString(context, entry, "label");
      cap.description = optionalString(context, entry, "description");
      cap.appliesTo = parseStringArray(context, entry.atOrDefault(context, "appliesTo"));
      cap.conflictsWith =
        parseStringArray(context, entry.atOrDefault(context, "conflictsWith"));
      cap.dependsOn = parseStringArray(context, entry.atOrDefault(context, "dependsOn"));

      if (const auto keysVal = entry.atOrDefault(context, "keys");
          keysVal != el::Value::Null)
      {
        for (const auto& kEntry : keysVal.arrayValue(context))
        {
          auto ck = CapabilityKey{};
          ck.key = kEntry.at(context, "key").stringValue(context);
          ck.type = parseValueType(optionalString(context, kEntry, "type"));
          ck.defaultValue = optionalString(context, kEntry, "default");
          ck.description = optionalString(context, kEntry, "description");
          ck.requiredKey = optionalBool(context, kEntry, "required", false);
          ck.defOnly = optionalBool(context, kEntry, "defOnly", false);
          cap.keys.push_back(std::move(ck));
        }
      }

      if (const auto scriptVal = entry.atOrDefault(context, "script");
          scriptVal != el::Value::Null)
      {
        auto cs = CapabilityScript{};
        cs.baseObject = optionalString(context, scriptVal, "baseObject");
        cs.moveType = optionalString(context, scriptVal, "moveType");
        cs.requiredAnims =
          parseStringArray(context, scriptVal.atOrDefault(context, "requiredAnims"));
        cs.fields = parseStringArray(context, scriptVal.atOrDefault(context, "fields"));
        cs.initLines =
          parseStringArray(context, scriptVal.atOrDefault(context, "initLines"));
        cs.torsoStates =
          parseStringArray(context, scriptVal.atOrDefault(context, "torsoStates"));
        cs.legsStates =
          parseStringArray(context, scriptVal.atOrDefault(context, "legsStates"));
        cs.helperMethods =
          parseStringArray(context, scriptVal.atOrDefault(context, "helperMethods"));
        cap.script = std::move(cs);
      }

      caps.push_back(std::move(cap));
    }

    return EntityCapabilityCatalog{std::move(caps)};
  }
  catch (const std::exception& e)
  {
    return Error{e.what()};
  }
}

bool hasCapability(const EntityBlueprint& bp, const std::string_view id)
{
  return std::ranges::any_of(
    bp.capabilities, [&](const auto& c) { return kdl::ci::str_is_equal(c, id); });
}

} // namespace

EntityCapabilityCatalog::EntityCapabilityCatalog(
  std::vector<EntityCapability> capabilities)
  : m_capabilities{std::move(capabilities)}
{
}

Result<EntityCapabilityCatalog> EntityCapabilityCatalog::parse(
  const std::string_view text)
{
  return el::parseExpression(el::ParseMode::Strict, text)
         | kdl::and_then([&](const auto& expression) -> Result<EntityCapabilityCatalog> {
             return el::withEvaluationContext([&](auto& context) {
               return parseCatalogExpression(context, expression);
             });
           });
}

Result<EntityCapabilityCatalog> EntityCapabilityCatalog::loadForGame(
  const GameConfig& gameConfig)
{
  const auto cfgPath = gameConfig.findConfigFile("EntityCapabilities.cfg");
  auto ec = std::error_code{};
  if (cfgPath.empty() || !std::filesystem::is_regular_file(cfgPath, ec))
  {
    return EntityCapabilityCatalog{};
  }

  auto stream = std::ifstream{cfgPath, std::ios::binary};
  if (!stream.is_open())
  {
    return Error{fmt::format("Failed to open '{}'", cfgPath)};
  }
  const auto text = std::string{
    std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
  return parse(text);
}

const std::vector<EntityCapability>& EntityCapabilityCatalog::capabilities() const
{
  return m_capabilities;
}

const EntityCapability* EntityCapabilityCatalog::find(const std::string_view id) const
{
  for (const auto& cap : m_capabilities)
  {
    if (kdl::ci::str_is_equal(cap.id, id))
    {
      return &cap;
    }
  }
  return nullptr;
}

bool EntityCapabilityCatalog::applies(
  const EntityCapability& cap, const EntityBlueprint& blueprint) const
{
  if (cap.appliesTo.empty())
  {
    return true;
  }
  const auto kindStr = blueprintClassKindToString(blueprint.kind);
  return std::ranges::any_of(
    cap.appliesTo, [&](const auto& a) { return kdl::ci::str_is_equal(a, kindStr); });
}

EntityBlueprint EntityCapabilityCatalog::withCapability(
  const EntityBlueprint& blueprint, const std::string_view id) const
{
  auto visited = std::unordered_set<std::string>{};
  std::function<EntityBlueprint(const EntityBlueprint&, std::string_view)>
    applyWithVisited =
      [&](const EntityBlueprint& bp, const std::string_view capId) -> EntityBlueprint {
    const auto lowerId = kdl::str_to_lower(capId);
    if (visited.contains(lowerId))
    {
      return bp;
    }

    const auto* cap = find(capId);
    if (cap == nullptr)
    {
      return bp;
    }
    visited.insert(lowerId);

    auto next = bp;

    // Remove conflicting capabilities first
    for (const auto& conflictId : cap->conflictsWith)
    {
      if (hasCapability(next, conflictId))
      {
        next = withoutCapability(next, conflictId);
      }
    }

    // Ensure dependencies first (cycle-safe via visited set)
    for (const auto& depId : cap->dependsOn)
    {
      if (!hasCapability(next, depId))
      {
        next = applyWithVisited(next, depId);
      }
    }

    if (!hasCapability(next, cap->id))
    {
      next.capabilities.push_back(cap->id);
    }

    // Add only missing keys and tag owner = cap->id
    for (const auto& ck : cap->keys)
    {
      if (ck.defOnly)
      {
        if (!findDefOnlyValue(next, ck.key))
        {
          next.defOnlyKeyValues.emplace_back(ck.key, ck.defaultValue);
        }
        continue;
      }

      if (findProperty(next, ck.key) == nullptr)
      {
        auto prop = BlueprintProperty{};
        prop.key = ck.key;
        prop.type = ck.type;
        prop.description = ck.description;
        prop.defaultValue = ck.defaultValue;
        prop.owner = cap->id;
        next.properties.push_back(std::move(prop));
      }
    }

    if (cap->script && !cap->script->baseObject.empty() && next.script.baseObject.empty())
    {
      next.script.baseObject = cap->script->baseObject;
    }

    return next;
  };

  return applyWithVisited(blueprint, id);
}

EntityBlueprint EntityCapabilityCatalog::withoutCapability(
  const EntityBlueprint& blueprint, const std::string_view id) const
{
  const auto* cap = find(id);
  auto next = blueprint;

  std::erase_if(
    next.capabilities, [&](const auto& c) { return kdl::ci::str_is_equal(c, id); });

  if (cap == nullptr)
  {
    return next;
  }

  // Build map of default values for keys owned by this capability
  std::erase_if(next.properties, [&](const BlueprintProperty& prop) {
    if (!kdl::ci::str_is_equal(prop.owner, cap->id))
    {
      return false;
    }
    for (const auto& ck : cap->keys)
    {
      if (kdl::ci::str_is_equal(ck.key, prop.key))
      {
        const auto currentVal = prop.defaultValue.value_or("");
        return currentVal == ck.defaultValue;
      }
    }
    return false;
  });

  return next;
}

std::vector<std::string> EntityCapabilityCatalog::detect(
  const EntityBlueprint& blueprint) const
{
  auto detected = std::vector<std::string>{};
  auto seen = std::unordered_set<std::string>{};

  auto addDetected = [&](const std::string& capId) {
    const auto lower = kdl::str_to_lower(capId);
    if (!seen.contains(lower))
    {
      seen.insert(lower);
      detected.push_back(capId);
    }
  };

  // Start with explicitly recorded capabilities
  for (const auto& c : blueprint.capabilities)
  {
    if (find(c) != nullptr)
    {
      addDetected(c);
    }
  }

  auto hasKeyNonEmpty = [&](const std::string_view key) -> bool {
    if (const auto* prop = findProperty(blueprint, key))
    {
      return prop->defaultValue && !prop->defaultValue->empty()
             && *prop->defaultValue != "0";
    }
    if (const auto defVal = findDefOnlyValue(blueprint, key))
    {
      return !defVal->empty() && *defVal != "0";
    }
    return false;
  };

  auto hasKeyPresent = [&](const std::string_view key) -> bool {
    return findProperty(blueprint, key) != nullptr
           || findDefOnlyValue(blueprint, key).has_value();
  };

  if (hasKeyPresent("fly_speed") || hasKeyPresent("bone_flytilt"))
  {
    addDetected("move.fly");
  }
  else if (hasKeyPresent("use_aas") && hasKeyPresent("turn_rate"))
  {
    addDetected("move.walk");
  }

  if (hasKeyPresent("melee_range"))
  {
    addDetected("combat.melee");
  }
  if (hasKeyPresent("def_projectile"))
  {
    addDetected("combat.ranged");
  }
  if (hasKeyNonEmpty("ambush"))
  {
    addDetected("combat.ambush");
  }
  if (hasKeyNonEmpty("spawner"))
  {
    addDetected("combat.spawner");
  }
  if (hasKeyNonEmpty("ragdoll"))
  {
    addDetected("death.ragdoll");
  }
  if (hasKeyNonEmpty("gib") || hasKeyNonEmpty("model_gib"))
  {
    addDetected("death.gibs");
  }
  if (hasKeyNonEmpty("burnaway") || hasKeyNonEmpty("smoke_burnParticleSystem"))
  {
    addDetected("death.burnaway");
  }
  if (hasKeyPresent("mtr_flashShader") || hasKeyPresent("flashRadius"))
  {
    addDetected("fx.muzzleflash");
  }
  if (hasKeyNonEmpty("smokeParticleSystem"))
  {
    addDetected("fx.smoke");
  }
  if (hasKeyNonEmpty("trigger"))
  {
    addDetected("int.triggerable");
  }
  if (hasKeyNonEmpty("broken"))
  {
    addDetected("int.breakable");
  }
  if (hasKeyNonEmpty("talks") || hasKeyNonEmpty("npc_name"))
  {
    addDetected("int.talker");
  }
  if (hasKeyPresent("light_radius"))
  {
    addDetected("int.light");
  }

  return detected;
}

} // namespace tb::mdl

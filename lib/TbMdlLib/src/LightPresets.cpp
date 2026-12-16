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

#include "mdl/LightPresets.h"

#include "base/Macros.h"
#include "el/EvaluationContext.h"
#include "el/ParseExpression.h"
#include "el/Types.h"
#include "el/Value.h"
#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityDefinition.h"
#include "mdl/EntityModelManager.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityRotation.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/LightVolume.h"
#include "mdl/LoadMaterialCollections.h"
#include "mdl/LockState.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/NodeContents.h"
#include "mdl/PatchNode.h"
#include "mdl/PropertyDefinition.h"
#include "mdl/WorldNode.h"

#include "kd/const_overload.h"
#include "kd/overload.h"
#include "kd/ranges/contains.h"
#include "kd/reflection_impl.h"
#include "kd/result.h"
#include "kd/string_compare.h"

#include "vm/mat.h"
#include "vm/scalar.h"
#include "vm/vec.h"
#include "vm/vec_io.h" // IWYU pragma: keep

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <ostream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace tb::mdl
{
namespace
{

constexpr auto PresetFieldCount = std::size_t{25};

constexpr auto PresetFieldNames = std::array<std::string_view, PresetFieldCount>{
  "hue",
  "intensity",
  "equalRadius",
  "radius",
  "range",
  "autoRange",
  "size",
  "start",
  "falloff",
  "center",
  "cone",
  "penumbra",
  "squareness",
  "energyClamp",
  "pattern",
  "patternStrength",
  "patternScale",
  "patternPhase",
  "effect",
  "effectSpeed",
  "effectAmount",
  "effectPhase",
  "castShadows",
  "skipSpecular",
  "volumetric",
};

double intensityOf(const vm::vec3d& color)
{
  return std::max(lightIntensity(color), 0.0);
}

vm::vec3d hueOf(const vm::vec3d& color)
{
  const auto intensity = intensityOf(color);
  return intensity > 0.0 ? color / intensity : vm::vec3d{1, 1, 1};
}

std::string_view presetTypeKey(const LightType type)
{
  switch (type)
  {
  case LightType::Point:
    return "point";
  case LightType::Spot:
    return "spot";
  case LightType::Sun:
    return "sun";
    switchDefault();
  }
}

std::optional<LightType> parsePresetTypeKey(const std::string_view name)
{
  if (kdl::ci::str_is_equal(name, "point") || kdl::ci::str_is_equal(name, "omni"))
  {
    return LightType::Point;
  }
  if (kdl::ci::str_is_equal(name, "spot"))
  {
    return LightType::Spot;
  }
  if (kdl::ci::str_is_equal(name, "sun"))
  {
    return LightType::Sun;
  }
  return std::nullopt;
}

std::string presetCommandName(const LightType type)
{
  switch (type)
  {
  case LightType::Point:
    return "Apply Point Light Preset";
  case LightType::Spot:
    return "Apply Spot Light Preset";
  case LightType::Sun:
    return "Apply Sun Light Preset";
    switchDefault();
  }
}

std::vector<LightPresetField> normalizeApplyFields(
  const LightType type, const std::vector<LightPresetField>& fields)
{
  const auto available = availablePresetFields(type);
  auto result = std::vector<LightPresetField>{};
  result.reserve(available.size());
  for (const auto field : available)
  {
    if (kdl::ranges::contains(fields, field))
    {
      result.push_back(field);
    }
  }
  return result;
}

bool isExplicitlyLocked(const Node& node)
{
  switch (node.lockState())
  {
  case LockState::Locked:
    return true;
  case LockState::Unlocked:
    return false;
  case LockState::Inherited:
    return node.parent() != nullptr && isExplicitlyLocked(*node.parent());
    switchDefault();
  }
}

std::vector<GroupNode*> collectAncestorGroups(Node* node)
{
  auto groups = std::vector<GroupNode*>{};
  for (auto* group = findContainingGroup(node); group != nullptr;
       group = findContainingGroup(group))
  {
    groups.push_back(group);
  }
  return groups;
}

bool isFogLightByShaders(
  const IndexedShaders* shaders,
  const bool haveMaterials,
  const LightProperties& light)
{
  if (lightUsesEmitter(light) || light.texture.empty())
  {
    return false;
  }
  if (haveMaterials && shaders)
  {
    const auto facts = lightShaderFacts(*shaders, light.texture);
    return facts && facts->fogLight;
  }
  return kdl::ci::str_is_prefix(light.texture, "fogs/")
         || kdl::ci::str_is_prefix(light.texture, "fogs\\");
}

el::Value toVec3Value(const vm::vec3d& v)
{
  return el::Value{el::ArrayType{el::Value{v.x()}, el::Value{v.y()}, el::Value{v.z()}}};
}

el::Value toPresetValue(const LightPreset& preset)
{
  const auto& p = preset.properties;
  const auto& e = p.emitter;

  auto map = el::MapType{
    {"color", toVec3Value(hueOf(p.color))},
    {"intensity", el::Value{intensityOf(p.color)}},
    {"energyClamp", el::Value{e.energyClamp}},
    {"pattern", el::Value{std::string{lightPatternName(e.pattern)}}},
    {"patternStrength", el::Value{e.patternStrength}},
    {"patternScale", el::Value{e.patternScale}},
    {"patternPhase", el::Value{e.patternPhase}},
    {"effect", el::Value{std::string{emitterEffectName(e.effect)}}},
    {"effectSpeed", el::Value{e.effectSpeed}},
    {"effectAmount", el::Value{e.effectAmount}},
    {"effectPhase", el::Value{e.effectPhase}},
    {"castShadows", el::Value{p.castShadows}},
    {"skipSpecular", el::Value{p.skipSpecular}},
    {"volumetric", el::Value{p.fog.volumetric}},
  };

  if (p.type == LightType::Spot)
  {
    map.emplace("range", el::Value{emitterRange(p.radius)});
    map.emplace("coneH", el::Value{e.coneH});
    map.emplace("coneV", el::Value{e.coneV});
    map.emplace("penumbra", el::Value{e.penumbra});
    map.emplace("squareness", el::Value{e.squareness});
  }
  else
  {
    map.emplace("equalRadius", el::Value{p.equalRadius});
    map.emplace("radius", toVec3Value(p.radius));
    map.emplace("hasCenter", el::Value{p.hasCenter});
    map.emplace("center", toVec3Value(p.center));
  }

  if (p.type != LightType::Sun)
  {
    map.emplace("autoRange", el::Value{e.autoRange});
    map.emplace("falloff", el::Value{std::string{lightFalloffName(e.falloff)}});
    map.emplace("size", el::Value{e.size});
    map.emplace("start", el::Value{e.start});
  }

  return el::Value{std::move(map)};
}

el::Value toApplyFieldsValue(const LightPreset& preset)
{
  auto fields = el::ArrayType{};
  const auto normalized = normalizeApplyFields(preset.properties.type, preset.applyFields);
  fields.reserve(normalized.size());
  for (const auto field : normalized)
  {
    fields.emplace_back(std::string{lightPresetFieldName(field)});
  }
  return el::Value{std::move(fields)};
}

template <typename T>
Error takeError(Result<T>&& result)
{
  return std::get<Error>(std::move(result).error());
}

Result<double> readFiniteNumber(
  const el::EvaluationContext& context, const el::Value& value, const std::string_view key)
{
  const auto number = value.numberValue(context);
  if (!vm::is_finite(number))
  {
    return Error{fmt::format("Light preset '{}' must be finite", key)};
  }
  return number;
}

Result<vm::vec3d> readVec3(
  const el::EvaluationContext& context, const el::Value& value, const std::string_view key)
{
  const auto& arr = value.arrayValue(context);
  if (arr.size() != 3u)
  {
    return Error{fmt::format("Light preset '{}' must have 3 components", key)};
  }

  auto result = vm::vec3d{};
  for (std::size_t i = 0; i < 3; ++i)
  {
    const auto number = arr[i].numberValue(context);
    if (!vm::is_finite(number))
    {
      return Error{fmt::format("Light preset '{}' components must be finite", key)};
    }
    result[i] = number;
  }
  return result;
}

Result<LightPreset> parsePreset(
  const el::EvaluationContext& context, const el::Value& value, const LightType type)
{
  if (!value.hasType(el::ValueType::Map))
  {
    return Error{
      fmt::format("Light preset '{}' must be a map", presetTypeKey(type))};
  }

  auto preset = defaultLightPreset(type);
  auto& p = preset.properties;
  auto& e = p.emitter;

  const auto hasKey = [&](const std::string& key) { return value.contains(context, key); };

  // Color and intensity
  auto hue = hueOf(p.color);
  auto intensity = intensityOf(p.color);
  const auto hasColor = hasKey("color");
  const auto hasIntensity = hasKey("intensity");
  if (hasColor)
  {
    auto parsed = readVec3(context, value.at(context, "color"), "color");
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    const auto maxComp = hasIntensity ? 1.0 : 8.0;
    hue =
      vm::clamp(parsed.value(), vm::vec3d{0, 0, 0}, vm::vec3d{maxComp, maxComp, maxComp});
  }
  if (hasIntensity)
  {
    auto parsed = readFiniteNumber(context, value.at(context, "intensity"), "intensity");
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    intensity = std::clamp(parsed.value(), 0.0, 8.0);
  }
  if (hasColor || hasIntensity)
  {
    p.color = hasIntensity ? hue * intensity : hue;
  }

  // Volume
  if (type == LightType::Spot)
  {
    if (hasKey("range"))
    {
      auto parsed = readFiniteNumber(context, value.at(context, "range"), "range");
      if (parsed.is_error())
      {
        return takeError(std::move(parsed));
      }
      const auto r = std::clamp(parsed.value(), MinEmitterRange, 131072.0);
      p.radius = vm::vec3d{r, r, r};
      p.equalRadius = true;
    }
    else if (hasKey("radius"))
    {
      auto parsed = readVec3(context, value.at(context, "radius"), "radius");
      if (parsed.is_error())
      {
        return takeError(std::move(parsed));
      }
      const auto r = std::clamp(emitterRange(parsed.value()), MinEmitterRange, 131072.0);
      p.radius = vm::vec3d{r, r, r};
      p.equalRadius = true;
    }

    if (hasKey("coneH"))
    {
      auto parsed = readFiniteNumber(context, value.at(context, "coneH"), "coneH");
      if (parsed.is_error())
      {
        return takeError(std::move(parsed));
      }
      e.coneH = std::clamp(parsed.value(), MinEmitterCone, MaxEmitterCone);
    }
    if (hasKey("coneV"))
    {
      auto parsed = readFiniteNumber(context, value.at(context, "coneV"), "coneV");
      if (parsed.is_error())
      {
        return takeError(std::move(parsed));
      }
      e.coneV = std::clamp(parsed.value(), MinEmitterCone, MaxEmitterCone);
    }
    if (hasKey("penumbra"))
    {
      auto parsed = readFiniteNumber(context, value.at(context, "penumbra"), "penumbra");
      if (parsed.is_error())
      {
        return takeError(std::move(parsed));
      }
      e.penumbra = std::clamp(parsed.value(), 0.0, 1.0);
    }
    if (hasKey("squareness"))
    {
      auto parsed =
        readFiniteNumber(context, value.at(context, "squareness"), "squareness");
      if (parsed.is_error())
      {
        return takeError(std::move(parsed));
      }
      e.squareness = std::clamp(parsed.value(), MinEmitterSquareness, MaxEmitterSquareness);
    }
  }
  else
  {
    if (hasKey("radius"))
    {
      auto parsed = readVec3(context, value.at(context, "radius"), "radius");
      if (parsed.is_error())
      {
        return takeError(std::move(parsed));
      }
      p.radius =
        vm::clamp(parsed.value(), vm::vec3d{1, 1, 1}, vm::vec3d{131072, 131072, 131072});
      p.equalRadius = p.radius.x() == p.radius.y() && p.radius.x() == p.radius.z();
    }
    else if (type == LightType::Point && hasKey("range"))
    {
      auto parsed = readFiniteNumber(context, value.at(context, "range"), "range");
      if (parsed.is_error())
      {
        return takeError(std::move(parsed));
      }
      const auto r = std::clamp(parsed.value(), MinEmitterRange, 131072.0);
      p.radius = vm::vec3d{r, r, r};
      p.equalRadius = true;
    }

    if (hasKey("equalRadius"))
    {
      p.equalRadius = value.at(context, "equalRadius").booleanValue(context);
      if (p.equalRadius)
      {
        const auto r =
          type == LightType::Point ? emitterRange(p.radius) : p.radius.x();
        p.radius = vm::vec3d{r, r, r};
      }
    }

    if (type == LightType::Point)
    {
      p = applyEmitterOmniRangeFloor(p);
    }

    if (hasKey("hasCenter"))
    {
      p.hasCenter = value.at(context, "hasCenter").booleanValue(context);
    }
    if (hasKey("center"))
    {
      auto parsed = readVec3(context, value.at(context, "center"), "center");
      if (parsed.is_error())
      {
        return takeError(std::move(parsed));
      }
      p.center = parsed.value();
    }
  }

  // Curve & reach (Point and Spot)
  if (type != LightType::Sun)
  {
    if (hasKey("autoRange"))
    {
      e.autoRange = value.at(context, "autoRange").booleanValue(context);
    }
    if (hasKey("falloff"))
    {
      const auto& name = value.at(context, "falloff").stringValue(context);
      const auto parsed = parseLightFalloffName(name);
      if (!parsed)
      {
        return Error{fmt::format("Unknown light preset falloff '{}'", name)};
      }
      e.falloff = *parsed;
    }
    if (hasKey("size"))
    {
      auto parsed = readFiniteNumber(context, value.at(context, "size"), "size");
      if (parsed.is_error())
      {
        return takeError(std::move(parsed));
      }
      e.size = std::clamp(parsed.value(), 1.0, 131072.0);
    }
    if (hasKey("start"))
    {
      auto parsed = readFiniteNumber(context, value.at(context, "start"), "start");
      if (parsed.is_error())
      {
        return takeError(std::move(parsed));
      }
      e.start = std::clamp(parsed.value(), 0.0, 131072.0);
    }

    const auto hasRange = hasKey("range") || hasKey("radius");
    const auto hasSize = hasKey("size");
    const auto hasReach =
      hasColor || hasIntensity || hasKey("falloff") || hasKey("autoRange") || hasSize
      || hasKey("start");
    if (hasRange && hasSize)
    {
      if (emitterRangeSetByHand(p))
      {
        e.autoRange = false;
      }
    }
    else if (hasRange)
    {
      p = applyEmitterAutoRange(p, EmitterEdit::Range);
    }
    else if (hasReach)
    {
      p = applyEmitterAutoRange(p, EmitterEdit::Reach);
    }

    e.start = clampEmitterStart(e.start, emitterRange(p.radius));
  }

  // Pattern, energy clamp, effect
  if (hasKey("energyClamp"))
  {
    e.energyClamp = value.at(context, "energyClamp").booleanValue(context);
  }
  if (hasKey("pattern"))
  {
    const auto& name = value.at(context, "pattern").stringValue(context);
    const auto parsed = parseLightPatternName(name);
    if (!parsed)
    {
      return Error{fmt::format("Unknown light preset pattern '{}'", name)};
    }
    e.pattern = *parsed;
  }
  if (hasKey("patternStrength"))
  {
    auto parsed =
      readFiniteNumber(context, value.at(context, "patternStrength"), "patternStrength");
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    e.patternStrength = std::clamp(parsed.value(), 0.0, 1.0);
  }
  if (hasKey("patternScale"))
  {
    auto parsed =
      readFiniteNumber(context, value.at(context, "patternScale"), "patternScale");
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    e.patternScale = std::clamp(parsed.value(), 0.01, 64.0);
  }
  if (hasKey("patternPhase"))
  {
    auto parsed =
      readFiniteNumber(context, value.at(context, "patternPhase"), "patternPhase");
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    e.patternPhase = std::clamp(parsed.value(), 0.0, 100.0);
  }

  if (hasKey("effect"))
  {
    const auto& name = value.at(context, "effect").stringValue(context);
    const auto parsed = parseEmitterEffectName(name);
    if (!parsed)
    {
      return Error{fmt::format("Unknown light preset effect '{}'", name)};
    }
    e.effect = *parsed;
  }
  if (hasKey("effectSpeed"))
  {
    auto parsed =
      readFiniteNumber(context, value.at(context, "effectSpeed"), "effectSpeed");
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    e.effectSpeed = std::clamp(parsed.value(), 0.0, 100.0);
  }
  if (hasKey("effectAmount"))
  {
    auto parsed =
      readFiniteNumber(context, value.at(context, "effectAmount"), "effectAmount");
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    e.effectAmount = std::clamp(parsed.value(), 0.0, 1.0);
  }
  if (hasKey("effectPhase"))
  {
    auto parsed =
      readFiniteNumber(context, value.at(context, "effectPhase"), "effectPhase");
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    e.effectPhase = std::clamp(parsed.value(), 0.0, 1.0);
  }

  // Misc & volumetric
  if (hasKey("castShadows"))
  {
    p.castShadows = value.at(context, "castShadows").booleanValue(context);
  }
  if (hasKey("skipSpecular"))
  {
    p.skipSpecular = value.at(context, "skipSpecular").booleanValue(context);
  }
  if (hasKey("volumetric"))
  {
    p.fog.volumetric =
      std::clamp(static_cast<int>(value.at(context, "volumetric").integerValue(context)), 0, 2);
  }

  // Always a clean emitter light with no transform or legacy texture/style keys
  p.type = type;
  p.hasLightOrigin = false;
  p.origin = vm::vec3d{0, 0, 0};
  p.texture.clear();
  p.style = -1;
  e.enabled = true;
  e.hasBlock = true;

  return preset;
}

Result<std::vector<LightPresetField>> parseApplyFields(
  const el::EvaluationContext& context, const el::Value& value, const LightType type)
{
  const auto& arr = value.arrayValue(context);
  auto fields = std::vector<LightPresetField>{};
  fields.reserve(arr.size());
  for (const auto& entry : arr)
  {
    const auto& name = entry.stringValue(context);
    if (const auto parsed = parseLightPresetFieldName(name))
    {
      fields.push_back(*parsed);
    }
  }
  return normalizeApplyFields(type, fields);
}

Result<LightPresetConfig> toLightPresetConfig(
  el::EvaluationContext& context, const el::ExpressionNode& expression)
{
  const auto root = expression.evaluate(context);
  if (!root.hasType(el::ValueType::Map))
  {
    return Error{"Light preset config must be a map"};
  }

  if (const auto version = root.at(context, "version").numberValue(context);
      version != 1.0)
  {
    return Error{fmt::format("Unsupported light preset config version {}", version)};
  }

  auto config = defaultLightPresetConfig();

  if (root.contains(context, "defaultType"))
  {
    const auto& typeStr = root.at(context, "defaultType").stringValue(context);
    const auto parsedType = parsePresetTypeKey(typeStr);
    if (!parsedType)
    {
      return Error{fmt::format("Unknown light preset defaultType '{}'", typeStr)};
    }
    config.defaultCreateType = *parsedType;
  }

  if (root.contains(context, "presets"))
  {
    const auto presetsVal = root.at(context, "presets");
    if (!presetsVal.hasType(el::ValueType::Map))
    {
      return Error{"Light preset config 'presets' must be a map"};
    }

    for (const auto type : {LightType::Point, LightType::Spot, LightType::Sun})
    {
      const auto key = std::string{presetTypeKey(type)};
      if (presetsVal.contains(context, key))
      {
        auto parsed = parsePreset(context, presetsVal.at(context, key), type);
        if (parsed.is_error())
        {
          return takeError(std::move(parsed));
        }
        presetForType(config, type) = std::move(parsed).value();
      }
    }
  }

  if (root.contains(context, "applyFields"))
  {
    const auto applyVal = root.at(context, "applyFields");
    if (!applyVal.hasType(el::ValueType::Map))
    {
      return Error{"Light preset config 'applyFields' must be a map"};
    }

    for (const auto type : {LightType::Point, LightType::Spot, LightType::Sun})
    {
      const auto key = std::string{presetTypeKey(type)};
      if (applyVal.contains(context, key))
      {
        auto parsed = parseApplyFields(context, applyVal.at(context, key), type);
        if (parsed.is_error())
        {
          return takeError(std::move(parsed));
        }
        presetForType(config, type).applyFields = std::move(parsed).value();
      }
    }
  }

  return config;
}

} // namespace

std::ostream& operator<<(std::ostream& lhs, const LightPresetField rhs)
{
  lhs << lightPresetFieldName(rhs);
  return lhs;
}

std::string_view lightPresetFieldName(const LightPresetField field)
{
  return PresetFieldNames[static_cast<std::size_t>(field)];
}

std::optional<LightPresetField> parseLightPresetFieldName(const std::string_view name)
{
  for (std::size_t i = 0; i < PresetFieldNames.size(); ++i)
  {
    if (kdl::ci::str_is_equal(PresetFieldNames[i], name))
    {
      return static_cast<LightPresetField>(i);
    }
  }
  return std::nullopt;
}

std::vector<LightPresetField> availablePresetFields(const LightType type)
{
  switch (type)
  {
  case LightType::Point:
    return {
      LightPresetField::Hue,
      LightPresetField::Intensity,
      LightPresetField::EqualRadius,
      LightPresetField::Radius,
      LightPresetField::Range,
      LightPresetField::AutoRange,
      LightPresetField::Size,
      LightPresetField::Start,
      LightPresetField::Falloff,
      LightPresetField::Center,
      LightPresetField::EnergyClamp,
      LightPresetField::Pattern,
      LightPresetField::PatternStrength,
      LightPresetField::PatternScale,
      LightPresetField::PatternPhase,
      LightPresetField::Effect,
      LightPresetField::EffectSpeed,
      LightPresetField::EffectAmount,
      LightPresetField::EffectPhase,
      LightPresetField::CastShadows,
      LightPresetField::SkipSpecular,
      LightPresetField::Volumetric,
    };
  case LightType::Spot:
    return {
      LightPresetField::Hue,
      LightPresetField::Intensity,
      LightPresetField::Range,
      LightPresetField::AutoRange,
      LightPresetField::Size,
      LightPresetField::Start,
      LightPresetField::Falloff,
      LightPresetField::Cone,
      LightPresetField::Penumbra,
      LightPresetField::Squareness,
      LightPresetField::EnergyClamp,
      LightPresetField::Pattern,
      LightPresetField::PatternStrength,
      LightPresetField::PatternScale,
      LightPresetField::PatternPhase,
      LightPresetField::Effect,
      LightPresetField::EffectSpeed,
      LightPresetField::EffectAmount,
      LightPresetField::EffectPhase,
      LightPresetField::CastShadows,
      LightPresetField::SkipSpecular,
      LightPresetField::Volumetric,
    };
  case LightType::Sun:
    return {
      LightPresetField::Hue,
      LightPresetField::Intensity,
      LightPresetField::EqualRadius,
      LightPresetField::Radius,
      LightPresetField::Center,
      LightPresetField::EnergyClamp,
      LightPresetField::Pattern,
      LightPresetField::PatternStrength,
      LightPresetField::PatternScale,
      LightPresetField::PatternPhase,
      LightPresetField::Effect,
      LightPresetField::EffectSpeed,
      LightPresetField::EffectAmount,
      LightPresetField::EffectPhase,
      LightPresetField::CastShadows,
      LightPresetField::SkipSpecular,
      LightPresetField::Volumetric,
    };
    switchDefault();
  }
}

kdl_reflect_impl(LightPreset);
kdl_reflect_impl(LightPresetConfig);
kdl_reflect_impl(ApplyLightPresetResult);

LightPreset defaultLightPreset(const LightType type)
{
  auto properties = seededEmitterLight(type, LightProperties{});
  properties.origin = vm::vec3d{0, 0, 0};
  properties.hasLightOrigin = false;
  properties.texture.clear();
  properties.style = -1;
  return LightPreset{
    std::move(properties),
    availablePresetFields(type),
  };
}

LightPresetConfig defaultLightPresetConfig()
{
  return LightPresetConfig{
    LightType::Point,
    defaultLightPreset(LightType::Point),
    defaultLightPreset(LightType::Spot),
    defaultLightPreset(LightType::Sun),
  };
}

const LightPreset& presetForType(const LightPresetConfig& config, const LightType type)
{
  switch (type)
  {
  case LightType::Point:
    return config.point;
  case LightType::Spot:
    return config.spot;
  case LightType::Sun:
    return config.sun;
    switchDefault();
  }
}

LightPreset& presetForType(LightPresetConfig& config, const LightType type)
{
  return const_cast<LightPreset&>(
    presetForType(static_cast<const LightPresetConfig&>(config), type));
}

bool hasApplyField(const LightPreset& preset, const LightPresetField field)
{
  return kdl::ranges::contains(preset.applyFields, field);
}

void setApplyField(
  LightPreset& preset, const LightPresetField field, const bool enabled)
{
  const auto present = hasApplyField(preset, field);
  if (enabled && !present)
  {
    preset.applyFields.push_back(field);
    preset.applyFields = normalizeApplyFields(preset.properties.type, preset.applyFields);
  }
  else if (!enabled && present)
  {
    std::erase(preset.applyFields, field);
  }
}

bool isLightEntityDefinition(const EntityDefinition& definition)
{
  if (kdl::ci::str_is_equal(definition.name, "light"))
  {
    return true;
  }

  const auto* spawnclass = getPropertyDefinition(definition, "spawnclass");
  return spawnclass && PropertyDefinition::defaultValue(*spawnclass) == "idLight";
}

Entity applyLightPresetToNewEntity(
  Entity entity,
  const LightPresetConfig& config,
  const EntityRotationPolicy /* policy */)
{
  const auto& preset = presetForType(config, config.defaultCreateType);
  auto light = preset.properties;
  light.type = config.defaultCreateType;
  light.emitter.enabled = true;
  light.emitter.hasBlock = true;
  light.hasLightOrigin = false;
  light.origin = vm::vec3d{0, 0, 0};
  light.texture.clear();
  light.style = -1;

  const auto diff = lightKeyDiff(entity, light);
  entity = applyLightPropertyUpdate(std::move(entity), diff);

  if (config.defaultCreateType == LightType::Spot)
  {
    applyEntityRotationUpdate(entity, lightRotationUpdate(entity, emitterSpotRotation()));
  }

  return entity;
}

std::optional<Entity> applyLightPresetToExistingEntity(
  const Entity& entity,
  const LightPreset& preset,
  const EntityRotationPolicy policy,
  const bool clearTextureAndStyle)
{
  const auto original = parseLightProperties(entity);
  if (original.hasLightOrigin || original.type != preset.properties.type)
  {
    return std::nullopt;
  }

  const auto wasEmitter = lightUsesEmitter(original);
  auto base = original;
  auto rotation = std::optional<vm::mat3x3d>{};

  if (!wasEmitter)
  {
    auto [converted, convRot] = asEmitterLight(entity, original, policy);
    base = std::move(converted);
    rotation = convRot;
    if (clearTextureAndStyle)
    {
      base.texture.clear();
      base.style = -1;
    }
  }

  const auto& src = preset.properties;
  const auto has = [&](const LightPresetField field) {
    return hasApplyField(preset, field);
  };

  // Color: hue and intensity can be applied independently
  const auto oldIntensity = intensityOf(base.color);
  const auto applyHue = has(LightPresetField::Hue);
  const auto applyIntensity = has(LightPresetField::Intensity);
  if (applyHue || applyIntensity)
  {
    const auto hue = applyHue ? hueOf(src.color) : hueOf(base.color);
    const auto intensity = applyIntensity ? intensityOf(src.color) : oldIntensity;
    base.color = hue * intensity;
  }

  auto reachEdited =
    applyIntensity || (applyHue && intensityOf(base.color) != oldIntensity);
  auto rangeEdited = false;
  auto sizeEdited = false;

  const auto presetCurveHasReach = emitterCurveHasReach(src.emitter.falloff);

  // Volume fields by light type
  switch (base.type)
  {
  case LightType::Point: {
    const auto applyRadius = !src.equalRadius && has(LightPresetField::Radius);
    const auto applyRange = has(LightPresetField::Range);
    const auto applyEqual = has(LightPresetField::EqualRadius);

    if (applyRadius)
    {
      base.radius = src.radius;
      base.equalRadius = false;
      base = applyEmitterOmniRangeFloor(base);
      rangeEdited = true;
    }
    else if (applyRange)
    {
      base = withEmitterRange(base, emitterRange(src.radius));
      if (applyEqual)
      {
        if (src.equalRadius)
        {
          const auto r = emitterRange(base.radius);
          base.radius = vm::vec3d{r, r, r};
          base.equalRadius = true;
        }
        else
        {
          base.equalRadius = false;
        }
      }
      base = applyEmitterOmniRangeFloor(base);
      rangeEdited = true;
    }
    else if (applyEqual)
    {
      if (src.equalRadius)
      {
        const auto r = emitterRange(base.radius);
        base.radius = vm::vec3d{r, r, r};
        base.equalRadius = true;
        base = applyEmitterOmniRangeFloor(base);
      }
      else
      {
        base.equalRadius = false;
      }
    }

    if (has(LightPresetField::Center))
    {
      base.hasCenter = src.hasCenter;
      base.center = src.center;
    }
    break;
  }
  case LightType::Spot: {
    if (has(LightPresetField::Range))
    {
      base = withEmitterRange(base, std::max(emitterRange(src.radius), MinEmitterRange));
      rangeEdited = true;
    }
    if (has(LightPresetField::Cone))
    {
      base.emitter.coneH = src.emitter.coneH;
      base.emitter.coneV = src.emitter.coneV;
    }
    if (has(LightPresetField::Penumbra))
    {
      base.emitter.penumbra = src.emitter.penumbra;
    }
    if (has(LightPresetField::Squareness))
    {
      base.emitter.squareness = src.emitter.squareness;
    }
    break;
  }
  case LightType::Sun: {
    const auto applyRadius = has(LightPresetField::Radius);
    const auto applyEqual = has(LightPresetField::EqualRadius);

    if (applyRadius)
    {
      base.radius = src.radius;
      base.equalRadius = src.equalRadius;
    }
    else if (applyEqual)
    {
      if (src.equalRadius)
      {
        base.radius = vm::vec3d{base.radius.x(), base.radius.x(), base.radius.x()};
        base.equalRadius = true;
      }
      else
      {
        base.equalRadius = false;
      }
    }

    if (has(LightPresetField::Center))
    {
      base.hasCenter = src.hasCenter;
      base.center = src.center;
    }
    break;
  }
    switchDefault();
  }

  // Falloff curve & auto-range fields (Point and Spot)
  if (base.type != LightType::Sun)
  {
    if (has(LightPresetField::Falloff))
    {
      base.emitter.falloff = src.emitter.falloff;
      reachEdited = true;
    }
    const auto applyReachFields =
      presetCurveHasReach && emitterCurveHasReach(base.emitter.falloff);
    if (applyReachFields && has(LightPresetField::AutoRange))
    {
      base.emitter.autoRange = src.emitter.autoRange;
      if (base.emitter.autoRange)
      {
        reachEdited = true;
      }
    }
    if (applyReachFields && has(LightPresetField::Size))
    {
      base.emitter.size = src.emitter.size;
      reachEdited = true;
      sizeEdited = true;
    }
    if (has(LightPresetField::Start))
    {
      base.emitter.start = src.emitter.start;
      reachEdited = true;
    }

    // Auto-range rule (trap 6):
    // - If reach inputs changed while Range/Radius was not overridden, recompute Range
    //   so emit_auto_range "1" stays in step instead of being read as hand-set next time.
    // - If Range/Radius was overridden while Size was not, recompute Size (and turn
    //   autoRange off on curves without a reach factor).
    // - If both Range/Radius and Size were explicitly applied, honor both and clear
    //   autoRange if the combined state is out of step with auto range.
    if (rangeEdited && sizeEdited)
    {
      if (emitterRangeSetByHand(base))
      {
        base.emitter.autoRange = false;
      }
    }
    else if (rangeEdited)
    {
      base = applyEmitterAutoRange(base, EmitterEdit::Range);
    }
    else if (reachEdited)
    {
      base = applyEmitterAutoRange(base, EmitterEdit::Reach);
    }

    base.emitter.start = clampEmitterStart(base.emitter.start, emitterRange(base.radius));
  }

  // Pattern, energy clamp, effect
  if (has(LightPresetField::Pattern))
  {
    base.emitter.pattern = src.emitter.pattern;
  }
  if (
    src.emitter.pattern != LightPattern::None
    && base.emitter.pattern != LightPattern::None)
  {
    if (has(LightPresetField::PatternStrength))
    {
      base.emitter.patternStrength = src.emitter.patternStrength;
    }
    if (has(LightPresetField::PatternScale))
    {
      base.emitter.patternScale = src.emitter.patternScale;
    }
    if (has(LightPresetField::PatternPhase))
    {
      base.emitter.patternPhase = src.emitter.patternPhase;
    }
  }

  if (has(LightPresetField::EnergyClamp))
  {
    base.emitter.energyClamp = src.emitter.energyClamp;
  }

  if (has(LightPresetField::Effect))
  {
    base.emitter.effect = src.emitter.effect;
  }
  if (src.emitter.effect != 0 && base.emitter.effect != 0)
  {
    if (has(LightPresetField::EffectSpeed))
    {
      base.emitter.effectSpeed = src.emitter.effectSpeed;
    }
    if (has(LightPresetField::EffectAmount))
    {
      base.emitter.effectAmount = src.emitter.effectAmount;
    }
    if (has(LightPresetField::EffectPhase))
    {
      base.emitter.effectPhase = src.emitter.effectPhase;
    }
  }

  // Misc & volumetric
  if (has(LightPresetField::CastShadows))
  {
    base.castShadows = src.castShadows;
  }
  if (has(LightPresetField::SkipSpecular))
  {
    base.skipSpecular = src.skipSpecular;
  }
  if (has(LightPresetField::Volumetric))
  {
    base.fog.volumetric = src.fog.volumetric;
  }

  const auto diff = lightKeyDiff(entity, base);
  const auto rotationUpdate =
    rotation ? lightRotationUpdate(entity, *rotation) : EntityRotationUpdate{};

  auto changed = applyLightPropertyUpdate(entity, diff);
  applyEntityRotationUpdate(changed, rotationUpdate);

  if (!wasEmitter)
  {
    // Emitters ignore scalar "light" and the five target keys; strip any unread/stale
    // ones (partial target keys on a Point, stale spot keys on a Sun, legacy "light").
    for (const auto* key :
         {&LightPropertyKeys::Light,
          &LightPropertyKeys::LightTarget,
          &LightPropertyKeys::LightUp,
          &LightPropertyKeys::LightRight,
          &LightPropertyKeys::LightStart,
          &LightPropertyKeys::LightEnd})
    {
      changed.removeProperty(*key);
    }

    if (clearTextureAndStyle)
    {
      changed.removeProperty(LightPropertyKeys::Texture);
      changed.removeProperty(LightPropertyKeys::Style);
    }
  }

  return changed == entity ? std::nullopt : std::optional{std::move(changed)};
}

ApplyLightPresetResult applyLightPresetToMap(Map& map, const LightPreset& preset)
{
  auto result = ApplyLightPresetResult{};
  const auto targetType = preset.properties.type;
  const auto policy = map.gameInfo().gameConfig.entityConfig.rotationPolicy;

  const auto shaders = map.entityModelManager().shaders();
  const auto haveMaterials = shaders && !shaders->shaders().empty();
  result.usedFogPrefixHeuristic = !haveMaterials;

  auto lightNodes = std::vector<EntityNode*>{};
  map.worldNode().accept(kdl::overload(
    [](auto&& thisLambda, WorldNode& node) { node.visitChildren(thisLambda); },
    [](auto&& thisLambda, LayerNode& node) { node.visitChildren(thisLambda); },
    [](auto&& thisLambda, GroupNode& node) { node.visitChildren(thisLambda); },
    [&](EntityNode& node) {
      if (isLightEntity(node.entity()))
      {
        lightNodes.push_back(&node);
      }
    },
    [](BrushNode&) {},
    [](PatchNode&) {}));

  struct GroupedLight
  {
    EntityNode* node;
    std::vector<GroupNode*> ancestors;
    bool explicitlyLocked;
    bool wasEmitter;
    std::optional<Entity> changedEntity;
  };

  auto nodesToSwap = std::vector<std::pair<Node*, NodeContents>>{};
  auto groupedLights = std::vector<GroupedLight>{};

  for (auto* entityNode : lightNodes)
  {
    const auto& entity = entityNode->entity();
    const auto light = parseLightProperties(entity);
    if (light.type != targetType)
    {
      continue;
    }

    if (isFogLightByShaders(shaders.get(), haveMaterials, light))
    {
      ++result.skippedFogCount;
      continue;
    }

    if (light.hasLightOrigin)
    {
      ++result.skippedLegacyCount;
      continue;
    }

    auto ancestors = collectAncestorGroups(entityNode);
    const auto explicitlyLocked = isExplicitlyLocked(*entityNode);
    const auto wasEmitter = lightUsesEmitter(light);

    if (ancestors.empty())
    {
      if (explicitlyLocked)
      {
        ++result.skippedLockedCount;
        continue;
      }

      if (auto changed = applyLightPresetToExistingEntity(entity, preset, policy, true))
      {
        nodesToSwap.emplace_back(entityNode, NodeContents{std::move(*changed)});
        ++result.changedCount;
        if (!wasEmitter)
        {
          ++result.convertedCount;
        }
      }
      continue;
    }

    auto changed = explicitlyLocked
                     ? std::nullopt
                     : applyLightPresetToExistingEntity(entity, preset, policy, true);
    groupedLights.push_back(GroupedLight{
      entityNode,
      std::move(ancestors),
      explicitlyLocked,
      wasEmitter,
      std::move(changed),
    });
  }

  // Score each group instance by how many of its matching lights are locked vs unlocked
  // and editable, so when one instance of a linked group has a locked copy we choose
  // another instance with unlocked copies instead.
  auto unlockedEditableCount = std::unordered_map<const GroupNode*, size_t>{};
  auto explicitlyLockedCount = std::unordered_map<const GroupNode*, size_t>{};
  auto editableIndices = std::vector<size_t>{};

  for (size_t i = 0u; i < groupedLights.size(); ++i)
  {
    const auto& entry = groupedLights[i];
    for (const auto* group : entry.ancestors)
    {
      if (entry.explicitlyLocked)
      {
        ++explicitlyLockedCount[group];
      }
      else if (entry.changedEntity)
      {
        ++unlockedEditableCount[group];
      }
    }

    if (!entry.explicitlyLocked && entry.changedEntity)
    {
      editableIndices.push_back(i);
    }
  }

  const auto countFor =
    [](const std::unordered_map<const GroupNode*, size_t>& mapCounts, const GroupNode* g) {
      const auto it = mapCounts.find(g);
      return it != mapCounts.end() ? it->second : size_t{0};
    };

  const auto scoreOf = [&](const GroupedLight& entry) {
    const auto* outer = entry.ancestors.back();
    const auto* inner = entry.ancestors.front();
    return std::tuple{
      countFor(explicitlyLockedCount, outer),
      std::numeric_limits<size_t>::max() - countFor(unlockedEditableCount, outer),
      countFor(explicitlyLockedCount, inner),
      std::numeric_limits<size_t>::max() - countFor(unlockedEditableCount, inner),
      entry.node->locked()};
  };

  std::ranges::stable_sort(
    editableIndices, [&](const size_t lhsIdx, const size_t rhsIdx) {
      return scoreOf(groupedLights[lhsIdx]) < scoreOf(groupedLights[rhsIdx]);
    });

  // Deduplicate across linked-group link sets (trap 4): at most one GroupNode per linkId
  // among all ancestor groups of nodes in nodesToSwap so checkLinkedGroupsToUpdate
  // succeeds and linked-group propagation mirrors edits to sibling instances cleanly.
  auto chosenGroupByLinkId = std::unordered_map<std::string, GroupNode*>{};
  auto editedEntityLinkIds = std::unordered_set<std::string>{};

  for (const auto idx : editableIndices)
  {
    auto& entry = groupedLights[idx];
    const auto conflictsWithChosen =
      std::ranges::any_of(entry.ancestors, [&](const GroupNode* group) {
        const auto it = chosenGroupByLinkId.find(group->linkId());
        return it != chosenGroupByLinkId.end() && it->second != group;
      });
    if (conflictsWithChosen)
    {
      continue;
    }

    for (auto* group : entry.ancestors)
    {
      chosenGroupByLinkId.try_emplace(group->linkId(), group);
    }

    editedEntityLinkIds.insert(entry.node->linkId());
    nodesToSwap.emplace_back(entry.node, NodeContents{std::move(*entry.changedEntity)});
  }

  // Record lights whose copy in the chosen instance is explicitly locked: propagation
  // leaves them unchanged in every sibling instance, so every instance is counted as
  // skipped rather than changed.
  auto lockedInChosenLinkIds = std::unordered_set<std::string>{};
  for (const auto& entry : groupedLights)
  {
    if (!entry.explicitlyLocked)
    {
      continue;
    }

    auto hasChosenAncestor = false;
    auto hasConflictingAncestor = false;
    for (const auto* group : entry.ancestors)
    {
      if (const auto it = chosenGroupByLinkId.find(group->linkId());
          it != chosenGroupByLinkId.end())
      {
        if (it->second == group)
        {
          hasChosenAncestor = true;
        }
        else
        {
          hasConflictingAncestor = true;
        }
      }
    }
    if (hasChosenAncestor && !hasConflictingAncestor)
    {
      lockedInChosenLinkIds.insert(entry.node->linkId());
    }
  }

  for (const auto& entry : groupedLights)
  {
    const auto& entityLinkId = entry.node->linkId();
    if (editedEntityLinkIds.contains(entityLinkId))
    {
      ++result.changedCount;
      if (!entry.wasEmitter)
      {
        ++result.convertedCount;
      }
    }
    else if (entry.explicitlyLocked || lockedInChosenLinkIds.contains(entityLinkId))
    {
      ++result.skippedLockedCount;
    }
  }

  if (nodesToSwap.empty())
  {
    result.changedCount = 0;
    result.convertedCount = 0;
    return result;
  }

  if (!updateNodeContents(map, presetCommandName(targetType), std::move(nodesToSwap)))
  {
    result.succeeded = false;
    result.changedCount = 0;
    result.convertedCount = 0;
  }

  return result;
}

el::Value toValue(const LightPresetConfig& config)
{
  return el::Value{el::MapType{
    {"version", el::Value{1.0}},
    {"defaultType", el::Value{std::string{presetTypeKey(config.defaultCreateType)}}},
    {"presets",
     el::Value{el::MapType{
       {"point", toPresetValue(config.point)},
       {"spot", toPresetValue(config.spot)},
       {"sun", toPresetValue(config.sun)},
     }}},
    {"applyFields",
     el::Value{el::MapType{
       {"point", toApplyFieldsValue(config.point)},
       {"spot", toApplyFieldsValue(config.spot)},
       {"sun", toApplyFieldsValue(config.sun)},
     }}},
  }};
}

Result<LightPresetConfig> parseLightPresetConfig(const std::string_view str)
{
  return el::parseExpression(el::ParseMode::Strict, str)
         | kdl::and_then([&](const auto& expression) {
             return el::withEvaluationContext(
               [&](auto& context) { return toLightPresetConfig(context, expression); });
           });
}

} // namespace tb::mdl

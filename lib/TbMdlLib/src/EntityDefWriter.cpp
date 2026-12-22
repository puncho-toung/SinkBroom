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

#include "mdl/EntityDefWriter.h"

#include "kd/string_compare.h"
#include "kd/string_format.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace tb::mdl
{
namespace
{

std::string escapeDefString(const std::string_view input)
{
  std::string out;
  out.reserve(input.size());
  for (const char c : input)
  {
    if (c == '"')
    {
      out.push_back('\'');
    }
    else if (c == '\r')
    {
      continue;
    }
    else if (c == '\n')
    {
      out += ' ';
    }
    else
    {
      out.push_back(c);
    }
  }
  return out;
}

std::string formatDefNumber(const double v)
{
  const auto rounded = std::round(v);
  if (std::abs(v - rounded) < 1e-6)
  {
    return fmt::format("{}", static_cast<long long>(rounded));
  }
  return fmt::format("{:g}", v);
}

std::string formatDefFloat(const float v)
{
  return fmt::format("{:.3g}", v);
}

std::string editorAnnotationPrefix(const BlueprintProperty& prop)
{
  const auto assetKind = assetKindForKey(prop.key);
  switch (assetKind)
  {
  case EntityAssetKind::Material:
    return "editor_mat";
  case EntityAssetKind::Model:
    return "editor_model";
  case EntityAssetKind::Gui:
    return "editor_gui";
  case EntityAssetKind::Sound:
    return "editor_snd";
  default:
    break;
  }

  switch (prop.type)
  {
  case BlueprintValueType::Integer:
    return "editor_int";
  case BlueprintValueType::Float:
    return "editor_float";
  case BlueprintValueType::Boolean:
    return "editor_bool";
  default:
    return "editor_var";
  }
}

BlueprintValueType valueTypeFromEditorPrefix(const std::string_view prefix)
{
  if (kdl::ci::str_is_equal(prefix, "editor_int"))
  {
    return BlueprintValueType::Integer;
  }
  if (kdl::ci::str_is_equal(prefix, "editor_float"))
  {
    return BlueprintValueType::Float;
  }
  if (kdl::ci::str_is_equal(prefix, "editor_bool"))
  {
    return BlueprintValueType::Boolean;
  }
  return BlueprintValueType::String;
}

bool parseVec3(const std::string_view text, vm::vec3d& out)
{
  auto iss = std::istringstream{std::string{text}};
  double x = 0.0, y = 0.0, z = 0.0;
  if (!(iss >> x >> y >> z))
  {
    return false;
  }
  out = vm::vec3d{x, y, z};
  return true;
}

std::vector<std::string> splitLines(const std::string_view text)
{
  auto lines = std::vector<std::string>{};
  size_t pos = 0u;
  while (pos <= text.size())
  {
    auto nl = text.find('\n', pos);
    if (nl == std::string_view::npos)
    {
      nl = text.size();
    }
    auto line = text.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r')
    {
      line.remove_suffix(1u);
    }
    lines.emplace_back(line);
    if (nl == text.size())
    {
      break;
    }
    pos = nl + 1u;
  }
  return lines;
}

} // namespace

std::string writeEntityDef(const EntityBlueprint& blueprint, const std::string_view eol)
{
  std::string out;
  out += fmt::format("entityDef {} {{", blueprint.name);
  out.append(eol);

  auto appendKV = [&](const std::string_view k, const std::string_view v) {
    out += fmt::format("\t\"{}\"\t\"{}\"", escapeDefString(k), escapeDefString(v));
    out.append(eol);
  };

  auto writtenKeys = std::unordered_set<std::string>{};

  // Inheritance
  if (!blueprint.bases.empty())
  {
    appendKV("inherit", blueprint.bases.front());
    writtenKeys.insert("inherit");
  }

  // Editor color (0..1 floats)
  if (blueprint.color)
  {
    const auto rgb = blueprint.color->to<RgbF>();
    appendKV(
      "editor_color",
      fmt::format(
        "{} {} {}",
        formatDefFloat(rgb.get<ColorChannel::r>()),
        formatDefFloat(rgb.get<ColorChannel::g>()),
        formatDefFloat(rgb.get<ColorChannel::b>())));
    writtenKeys.insert("editor_color");
  }

  // Editor bounds
  if (blueprint.kind == BlueprintClassKind::Solid)
  {
    appendKV("editor_mins", "?");
    appendKV("editor_maxs", "?");
    writtenKeys.insert("editor_mins");
    writtenKeys.insert("editor_maxs");
  }
  else if (blueprint.size)
  {
    const auto& mn = blueprint.size->min;
    const auto& mx = blueprint.size->max;
    appendKV(
      "editor_mins",
      fmt::format(
        "{} {} {}",
        formatDefNumber(mn.x()),
        formatDefNumber(mn.y()),
        formatDefNumber(mn.z())));
    appendKV(
      "editor_maxs",
      fmt::format(
        "{} {} {}",
        formatDefNumber(mx.x()),
        formatDefNumber(mx.y()),
        formatDefNumber(mx.z())));
    writtenKeys.insert("editor_mins");
    writtenKeys.insert("editor_maxs");
  }

  // Description -> editor_usage, editor_usage1..N
  if (!blueprint.description.empty())
  {
    const auto lines = splitLines(blueprint.description);
    for (size_t i = 0u; i < lines.size(); ++i)
    {
      if (i == 0u)
      {
        appendKV("editor_usage", lines[i]);
        writtenKeys.insert("editor_usage");
      }
      else
      {
        const auto key = fmt::format("editor_usage{}", i);
        appendKV(key, lines[i]);
        writtenKeys.insert(key);
      }
    }
  }

  // Editor annotations for documented properties
  for (const auto& prop : blueprint.properties)
  {
    if (prop.key.empty() || kdl::ci::str_is_equal(prop.key, "name")
        || kdl::ci::str_is_equal(prop.key, "target"))
    {
      continue;
    }
    if (!prop.description.empty())
    {
      const auto defKey =
        kdl::ci::str_is_equal(prop.key, "color") ? std::string{"_color"} : prop.key;
      const auto annotKey =
        fmt::format("{} {}", editorAnnotationPrefix(prop), defKey);
      appendKV(annotKey, prop.description);
      writtenKeys.insert(kdl::str_to_lower(annotKey));
    }
  }

  // Property defaults
  for (const auto& prop : blueprint.properties)
  {
    if (prop.key.empty() || !prop.defaultValue)
    {
      continue;
    }
    // Skip editor-only target_source/target_destination empty defaults
    if (
      (prop.type == BlueprintValueType::TargetSource
       || prop.type == BlueprintValueType::TargetDestination)
      && prop.defaultValue->empty())
    {
      continue;
    }
    const auto defKey =
      kdl::ci::str_is_equal(prop.key, "color") ? std::string{"_color"} : prop.key;
    const auto lowerKey = kdl::str_to_lower(defKey);
    if (!writtenKeys.contains(lowerKey))
    {
      appendKV(defKey, *prop.defaultValue);
      writtenKeys.insert(lowerKey);
    }
  }

  // If custom/generated script has an objectName and scriptobject wasn't already written
  if (
    blueprint.script.mode != ScriptMode::Inherit && !blueprint.script.objectName.empty()
    && !writtenKeys.contains("scriptobject"))
  {
    appendKV("scriptobject", blueprint.script.objectName);
    writtenKeys.insert("scriptobject");
  }

  // Def-only key/values
  for (const auto& [k, v] : blueprint.defOnlyKeyValues)
  {
    const auto lowerKey = kdl::str_to_lower(k);
    if (!k.empty() && !writtenKeys.contains(lowerKey))
    {
      appendKV(k, v);
      writtenKeys.insert(lowerKey);
    }
  }

  out += "}";
  return out;
}

EntityBlueprint mergeEntityDefIntoBlueprint(
  EntityBlueprint base, const Doom3EntityDef& def)
{
  if (base.name.empty())
  {
    base.name = def.name;
  }

  std::optional<vm::vec3d> mins;
  std::optional<vm::vec3d> maxs;
  bool isBrushSize = false;

  auto usageLines = std::vector<std::pair<int, std::string>>{};
  auto editorDescs = std::unordered_map<std::string, std::pair<BlueprintValueType, std::string>>{};

  for (const auto& [k, v] : def.entries)
  {
    const auto lower = kdl::str_to_lower(k);
    if (lower == "inherit")
    {
      if (!v.empty() && std::ranges::find(base.bases, v) == base.bases.end())
      {
        base.bases.push_back(v);
      }
      continue;
    }
    if (lower == "editor_color")
    {
      vm::vec3d rgb{};
      if (!base.color && parseVec3(v, rgb))
      {
        base.color = Color{RgbaF{
          static_cast<float>(std::clamp(rgb.x(), 0.0, 1.0)),
          static_cast<float>(std::clamp(rgb.y(), 0.0, 1.0)),
          static_cast<float>(std::clamp(rgb.z(), 0.0, 1.0)),
          1.0f}};
      }
      continue;
    }
    if (lower == "editor_mins")
    {
      if (v == "?")
      {
        isBrushSize = true;
      }
      else
      {
        vm::vec3d vec{};
        if (parseVec3(v, vec))
        {
          mins = vec;
        }
      }
      continue;
    }
    if (lower == "editor_maxs")
    {
      if (v == "?")
      {
        isBrushSize = true;
      }
      else
      {
        vm::vec3d vec{};
        if (parseVec3(v, vec))
        {
          maxs = vec;
        }
      }
      continue;
    }
    if (lower == "editor_usage")
    {
      usageLines.emplace_back(0, v);
      continue;
    }
    if (lower.starts_with("editor_usage"))
    {
      const auto suffix = lower.substr(std::string_view{"editor_usage"}.size());
      try
      {
        const auto idx = std::stoi(suffix);
        usageLines.emplace_back(idx, v);
      }
      catch (...)
      {
        usageLines.emplace_back(99, v);
      }
      continue;
    }
    if (lower.starts_with("editor_"))
    {
      const auto space = k.find(' ');
      if (space != std::string::npos)
      {
        const auto prefix = std::string_view{k}.substr(0u, space);
        const auto propKey = std::string{std::string_view{k}.substr(space + 1u)};
        if (!propKey.empty())
        {
          editorDescs[kdl::str_to_lower(propKey)] = {
            valueTypeFromEditorPrefix(prefix), v};
        }
      }
      continue;
    }
  }

  if (isBrushSize)
  {
    base.kind = BlueprintClassKind::Solid;
    base.size = std::nullopt;
  }
  else if (!base.size && mins && maxs)
  {
    base.size = vm::bbox3d{*mins, *maxs};
  }

  if (base.description.empty() && !usageLines.empty())
  {
    std::sort(
      usageLines.begin(),
      usageLines.end(),
      [](const auto& a, const auto& b) { return a.first < b.first; });
    std::string desc;
    for (size_t i = 0u; i < usageLines.size(); ++i)
    {
      if (i > 0u)
      {
        desc += '\n';
      }
      desc += usageLines[i].second;
    }
    base.description = std::move(desc);
  }

  // Merge non-editor key/value entries into properties or defOnlyKeyValues
  for (const auto& [k, v] : def.entries)
  {
    const auto lower = kdl::str_to_lower(k);
    if (lower == "inherit" || lower.starts_with("editor_"))
    {
      continue;
    }

    if (auto* existing = findProperty(base, k))
    {
      if (!existing->defaultValue)
      {
        existing->defaultValue = v;
      }
      if (existing->description.empty())
      {
        if (const auto it = editorDescs.find(lower); it != editorDescs.end())
        {
          existing->description = it->second.second;
        }
      }
    }
    else
    {
      auto prop = BlueprintProperty{};
      prop.key = k;
      prop.defaultValue = v;
      if (const auto it = editorDescs.find(lower); it != editorDescs.end())
      {
        prop.type = it->second.first;
        prop.description = it->second.second;
      }
      else if (lower == "_color")
      {
        prop.type = BlueprintValueType::Color1;
      }
      else
      {
        prop.type = BlueprintValueType::String;
      }
      base.properties.push_back(std::move(prop));
    }
  }

  // Also add any documented editor_* properties that had no explicit default value
  for (const auto& [k, v] : def.entries)
  {
    const auto lower = kdl::str_to_lower(k);
    if (!lower.starts_with("editor_"))
    {
      continue;
    }
    const auto space = k.find(' ');
    if (space == std::string::npos)
    {
      continue;
    }
    const auto prefix = std::string_view{k}.substr(0u, space);
    const auto propKey = std::string{std::string_view{k}.substr(space + 1u)};
    if (propKey.empty() || findProperty(base, propKey) != nullptr)
    {
      continue;
    }
    auto prop = BlueprintProperty{};
    prop.key = propKey;
    prop.type = valueTypeFromEditorPrefix(prefix);
    prop.description = v;
    base.properties.push_back(std::move(prop));
  }

  if (const auto* scriptObjProp = findProperty(base, "scriptobject");
      scriptObjProp != nullptr && scriptObjProp->defaultValue
      && !scriptObjProp->defaultValue->empty() && base.script.objectName.empty())
  {
    base.script.objectName = *scriptObjProp->defaultValue;
  }

  return base;
}

EntityBlueprint blueprintFromEntityDef(const Doom3EntityDef& def)
{
  auto bp = EntityBlueprint{};
  bp.name = def.name;
  return mergeEntityDefIntoBlueprint(std::move(bp), def);
}

} // namespace tb::mdl

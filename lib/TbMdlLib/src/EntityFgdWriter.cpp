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

#include "mdl/EntityFgdWriter.h"

#include "kd/string_utils.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <sstream>

namespace tb::mdl
{
namespace
{

std::string sanitizeFgdString(const std::string_view input)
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
      out.push_back(' ');
    }
    else
    {
      out.push_back(c);
    }
  }
  return out;
}

std::string formatCoord(const double v)
{
  const auto rounded = std::round(v);
  if (std::abs(v - rounded) < 1e-6)
  {
    return fmt::format("{}", static_cast<long long>(rounded));
  }
  return fmt::format("{:g}", v);
}

std::string fgdTypeName(const BlueprintProperty& prop)
{
  switch (prop.type)
  {
  case BlueprintValueType::String:
    return "string";
  case BlueprintValueType::Integer:
    return "integer";
  case BlueprintValueType::Float:
    return "float";
  case BlueprintValueType::Boolean:
    return "integer";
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
    return !prop.rawType.empty() ? prop.rawType : "string";
  }
  return "string";
}

bool isIntegerLiteral(const std::string_view sv)
{
  if (sv.empty())
  {
    return false;
  }
  size_t i = (sv.front() == '-' || sv.front() == '+') ? 1u : 0u;
  if (i >= sv.size())
  {
    return false;
  }
  for (; i < sv.size(); ++i)
  {
    if (sv[i] < '0' || sv[i] > '9')
    {
      return false;
    }
  }
  return true;
}

std::string normalizeRelativeInclude(std::string path)
{
  std::replace(path.begin(), path.end(), '\\', '/');
  return path;
}

} // namespace

std::string writeFgdMetadata(const EntityBlueprint& blueprint)
{
  auto parts = std::vector<std::string>{};

  if (!blueprint.capabilities.empty())
  {
    parts.push_back(
      fmt::format("caps={}", kdl::str_join(blueprint.capabilities, ",")));
  }
  if (!blueprint.defFile.empty())
  {
    parts.push_back(fmt::format("def={}", normalizeRelativeInclude(blueprint.defFile)));
  }
  if (!blueprint.scriptFile.empty())
  {
    parts.push_back(
      fmt::format("script={}", normalizeRelativeInclude(blueprint.scriptFile)));
  }
  if (blueprint.script.mode != ScriptMode::Inherit)
  {
    parts.push_back(fmt::format("mode={}", scriptModeToString(blueprint.script.mode)));
  }

  if (parts.empty())
  {
    return {};
  }

  return fmt::format("// @sinkbroom v1 {}", kdl::str_join(parts, " "));
}

std::string writeFgdClass(const EntityBlueprint& blueprint, const std::string_view eol)
{
  std::string out;

  // Class directive
  switch (blueprint.kind)
  {
  case BlueprintClassKind::Point:
    out += "@PointClass";
    break;
  case BlueprintClassKind::Solid:
    out += "@SolidClass";
    break;
  case BlueprintClassKind::Base:
    out += "@BaseClass";
    break;
  }

  // base(...)
  if (!blueprint.bases.empty())
  {
    out += fmt::format(" base({})", kdl::str_join(blueprint.bases, ", "));
  }

  // color(r g b)
  if (blueprint.color)
  {
    const auto rgb = blueprint.color->to<RgbB>();
    out += fmt::format(
      " color({} {} {})",
      static_cast<int>(rgb.get<ColorChannel::r>()),
      static_cast<int>(rgb.get<ColorChannel::g>()),
      static_cast<int>(rgb.get<ColorChannel::b>()));
  }

  // size(...) (only meaningful for PointClass or BaseClass)
  if (blueprint.size && blueprint.kind != BlueprintClassKind::Solid)
  {
    const auto& mn = blueprint.size->min;
    const auto& mx = blueprint.size->max;
    out += fmt::format(
      " size({} {} {}, {} {} {})",
      formatCoord(mn.x()),
      formatCoord(mn.y()),
      formatCoord(mn.z()),
      formatCoord(mx.x()),
      formatCoord(mx.y()),
      formatCoord(mx.z()));
  }

  // model(...)
  if (blueprint.modelExpression && !blueprint.modelExpression->empty())
  {
    out += fmt::format(" model({})", *blueprint.modelExpression);
  }

  // Extra preserved header attributes
  for (const auto& attr : blueprint.extraHeaderAttributes)
  {
    if (attr.rawArguments.empty())
    {
      out += fmt::format(" {}", attr.name);
    }
    else
    {
      out += fmt::format(" {}({})", attr.name, attr.rawArguments);
    }
  }

  out += fmt::format(" = {}", blueprint.name);
  if (!blueprint.description.empty())
  {
    out += fmt::format(" : \"{}\"", sanitizeFgdString(blueprint.description));
  }

  out.append(eol);
  out += "[";
  out.append(eol);

  for (const auto& prop : blueprint.properties)
  {
    const auto typeStr = fgdTypeName(prop);
    const auto desc = sanitizeFgdString(prop.description);
    const auto ro = prop.readOnly ? " readonly" : "";

    if (prop.type == BlueprintValueType::Flags)
    {
      out += fmt::format("\t{}({}){}", prop.key, typeStr, ro);
      out += " =";
      out.append(eol);
      out += "\t[";
      out.append(eol);
      for (const auto& flag : prop.flags)
      {
        out += fmt::format(
          "\t\t{} : \"{}\" : {}",
          flag.value,
          sanitizeFgdString(flag.label),
          flag.defaultOn ? 1 : 0);
        out.append(eol);
      }
      out += "\t]";
      out.append(eol);
      continue;
    }

    if (prop.type == BlueprintValueType::Choices)
    {
      out += fmt::format("\t{}({}){} : \"{}\"", prop.key, typeStr, ro, desc);
      if (prop.defaultValue)
      {
        if (isIntegerLiteral(*prop.defaultValue))
        {
          out += fmt::format(" : {}", *prop.defaultValue);
        }
        else
        {
          out += fmt::format(" : \"{}\"", sanitizeFgdString(*prop.defaultValue));
        }
      }
      out += " =";
      out.append(eol);
      out += "\t[";
      out.append(eol);
      for (const auto& choice : prop.choices)
      {
        if (isIntegerLiteral(choice.value))
        {
          out += fmt::format(
            "\t\t{} : \"{}\"", choice.value, sanitizeFgdString(choice.label));
        }
        else
        {
          out += fmt::format(
            "\t\t\"{}\" : \"{}\"",
            sanitizeFgdString(choice.value),
            sanitizeFgdString(choice.label));
        }
        out.append(eol);
      }
      out += "\t]";
      out.append(eol);
      continue;
    }

    out += fmt::format("\t{}({}){} : \"{}\"", prop.key, typeStr, ro, desc);
    if (prop.defaultValue)
    {
      if (
        (prop.type == BlueprintValueType::Integer
         || prop.type == BlueprintValueType::Boolean)
        && isIntegerLiteral(*prop.defaultValue))
      {
        out += fmt::format(" : {}", *prop.defaultValue);
      }
      else
      {
        out += fmt::format(" : \"{}\"", sanitizeFgdString(*prop.defaultValue));
      }
    }
    out.append(eol);
  }

  out += "]";
  return out;
}

std::string writeFgdClassWithMetadata(
  const EntityBlueprint& blueprint, const std::string_view eol)
{
  const auto meta = writeFgdMetadata(blueprint);
  const auto cls = writeFgdClass(blueprint, eol);
  if (meta.empty())
  {
    return cls;
  }
  return fmt::format("{}{}{}", meta, eol, cls);
}

std::string makeNewFgdCollectionText(
  const NewCollectionMode mode,
  const std::string& includeRelativePath,
  const std::string& flattenedSourceText,
  const std::string_view eol)
{
  switch (mode)
  {
  case NewCollectionMode::Overlay: {
    const auto rel = normalizeRelativeInclude(includeRelativePath);
    if (rel.empty())
    {
      return fmt::format("// Custom SinkBroom FGD overlay{}", eol);
    }
    return fmt::format(
      "// Custom SinkBroom FGD overlay{}@include \"{}\"{}{}", eol, rel, eol, eol);
  }
  case NewCollectionMode::StandaloneFork: {
    std::string out = fmt::format("// Standalone SinkBroom FGD collection{}{}", eol, eol);
    out += flattenedSourceText;
    if (!out.empty() && out.back() != '\n')
    {
      out.append(eol);
    }
    return out;
  }
  case NewCollectionMode::Empty:
    return fmt::format("// Custom SinkBroom FGD collection{}", eol);
  }
  return {};
}

} // namespace tb::mdl

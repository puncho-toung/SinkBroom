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

#include "mdl/EntityCodeGenerator.h"

#include "mdl/EntityDefWriter.h"
#include "mdl/EntityFgdWriter.h"
#include "mdl/EntityScriptWriter.h"

#include "kd/string_compare.h"
#include "kd/string_format.h"

#include <fmt/format.h>

#include <algorithm>
#include <unordered_set>

namespace tb::mdl
{
namespace
{

std::optional<std::string> resolveEffectiveValue(
  const EntityBlueprint& bp,
  const std::string_view key,
  const EntityCodeContext& ctx)
{
  if (ctx.collection != nullptr)
  {
    return ctx.collection->effectiveDefault(bp, key, ctx.defaultColor);
  }
  if (const auto* prop = findProperty(bp, key); prop != nullptr && prop->defaultValue)
  {
    return prop->defaultValue;
  }
  return findDefOnlyValue(bp, key);
}

} // namespace

GeneratedEntityCode generateEntityCode(
  const EntityBlueprint& blueprint, const EntityCodeContext& context)
{
  auto out = GeneratedEntityCode{};

  // 1. Validate entity name
  if (const auto nameErr = validateEntityName(blueprint.name))
  {
    out.problems.push_back(
      CodeProblem{CodeProblemSeverity::Error, "name", *nameErr});
  }

  // 2. Check duplicate property keys
  {
    auto seenKeys = std::unordered_set<std::string>{};
    for (const auto& prop : blueprint.properties)
    {
      if (prop.key.empty())
      {
        out.problems.push_back(CodeProblem{
          CodeProblemSeverity::Error,
          "properties",
          "Property key cannot be empty."});
        continue;
      }
      const auto lower = kdl::str_to_lower(prop.key);
      if (seenKeys.contains(lower))
      {
        out.problems.push_back(CodeProblem{
          CodeProblemSeverity::Warning,
          prop.key,
          fmt::format("Duplicate property key '{}'.", prop.key)});
      }
      else
      {
        seenKeys.insert(lower);
      }
    }
  }

  // 3. Validate capability required keys
  const auto emptyCatalog = EntityCapabilityCatalog{};
  const auto& catalog = context.catalog != nullptr ? *context.catalog : emptyCatalog;

  for (const auto& capId : blueprint.capabilities)
  {
    const auto* cap = catalog.find(capId);
    if (cap == nullptr)
    {
      continue;
    }
    for (const auto& ck : cap->keys)
    {
      if (ck.requiredKey)
      {
        const auto val = resolveEffectiveValue(blueprint, ck.key, context);
        if (!val || val->empty())
        {
          out.problems.push_back(CodeProblem{
            CodeProblemSeverity::Warning,
            ck.key,
            fmt::format(
              "Capability '{}' expects a value for '{}'.", cap->label, ck.key)});
        }
      }
    }
  }

  // 4. Generate FGD + Def
  out.fgdMeta = writeFgdMetadata(blueprint);
  out.fgdClass = writeFgdClass(blueprint, context.eol);
  out.def = writeEntityDef(blueprint, context.eol);

  // 5. Generate or take Custom script
  if (blueprint.script.mode == ScriptMode::Generated)
  {
    auto gen = writeMonsterScript(blueprint, catalog, context.eol);
    out.script = std::move(gen.text);
    out.requiredAnims = std::move(gen.requiredAnims);
  }
  else if (blueprint.script.mode == ScriptMode::Custom)
  {
    out.script = blueprint.script.customText;
  }

  if (!out.script.empty())
  {
    if (const auto issue = checkScriptBalance(out.script))
    {
      out.problems.push_back(CodeProblem{
        CodeProblemSeverity::Error,
        "script",
        fmt::format("Line {}: {}", issue->line, issue->message)});
    }
  }

  // 6. Check required animations against indexed model decl if available
  if (context.assetIndex != nullptr && !out.requiredAnims.empty())
  {
    if (const auto modelVal = resolveEffectiveValue(blueprint, "model", context);
        modelVal && !modelVal->empty())
    {
      const auto modelAnims = context.assetIndex->animationsForModel(*modelVal);
      if (!modelAnims.empty())
      {
        for (const auto& reqAnim : out.requiredAnims)
        {
          const bool hasAnim = std::ranges::any_of(modelAnims, [&](const auto& a) {
            return kdl::ci::str_is_equal(a, reqAnim);
          });
          if (!hasAnim)
          {
            out.problems.push_back(CodeProblem{
              CodeProblemSeverity::Warning,
              "model",
              fmt::format(
                "Model '{}' does not declare animation '{}' used by generated script.",
                *modelVal,
                reqAnim)});
          }
        }
      }
    }
  }

  return out;
}

} // namespace tb::mdl

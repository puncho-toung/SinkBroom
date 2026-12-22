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

#include "mdl/EntityScriptWriter.h"

#include "kd/string_compare.h"

#include <fmt/format.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <unordered_set>

namespace tb::mdl
{
namespace
{

std::string normalizeForHash(const std::string_view input)
{
  std::string out;
  out.reserve(input.size());
  for (size_t i = 0u; i < input.size(); ++i)
  {
    if (input[i] == '\r')
    {
      if (i + 1u < input.size() && input[i + 1u] == '\n')
      {
        continue;
      }
      out.push_back('\n');
    }
    else
    {
      out.push_back(input[i]);
    }
  }
  while (!out.empty() && (out.back() == '\n' || out.back() == ' ' || out.back() == '\t'))
  {
    out.pop_back();
  }
  return out;
}

std::string sanitizeScriptIdentifier(const std::string_view raw)
{
  std::string out;
  out.reserve(raw.size());
  for (const char c : raw)
  {
    const auto uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) != 0 || c == '_')
    {
      out.push_back(c);
    }
    else
    {
      out.push_back('_');
    }
  }
  if (out.empty())
  {
    return "custom_entity";
  }
  if (std::isdigit(static_cast<unsigned char>(out.front())) != 0)
  {
    out.insert(out.begin(), '_');
  }
  return out;
}

void appendUnique(std::vector<std::string>& target, const std::string& value)
{
  if (
    !value.empty()
    && std::ranges::none_of(
      target, [&](const auto& existing) { return kdl::ci::str_is_equal(existing, value); }))
  {
    target.push_back(value);
  }
}

void emitStateBody(
  std::string& out,
  const std::string_view objName,
  const std::string_view stateName,
  const std::string_view eol)
{
  out += fmt::format("void {}::{}() {{", objName, stateName);
  out.append(eol);

  if (stateName == "Torso_Idle")
  {
    out += "\tplayCycle( ANIMCHANNEL_TORSO, \"idle\" );";
    out.append(eol);
    out += "\teachFrame { if ( AI_PAIN ) { animState( ANIMCHANNEL_TORSO, \"Torso_Pain\", 4 ); } }";
    out.append(eol);
  }
  else if (stateName == "Torso_Fly")
  {
    out += "\tplayCycle( ANIMCHANNEL_TORSO, \"fly\" );";
    out.append(eol);
    out += "\teachFrame { if ( AI_PAIN ) { animState( ANIMCHANNEL_TORSO, \"Torso_Pain\", 4 ); } }";
    out.append(eol);
  }
  else if (stateName == "Torso_Pain")
  {
    out += "\tplayAnim( ANIMCHANNEL_TORSO, \"pain\" );";
    out.append(eol);
    out += "\twhile( !animDone( ANIMCHANNEL_TORSO, 4 ) ) { waitFrame(); }";
    out.append(eol);
    out += "\tfinishAction( \"pain\" );";
    out.append(eol);
    out += "\tanimState( ANIMCHANNEL_TORSO, \"Torso_Idle\", 4 );";
    out.append(eol);
  }
  else if (stateName == "Torso_MeleeAttack")
  {
    out += "\tplayAnim( ANIMCHANNEL_TORSO, \"melee_attack1\" );";
    out.append(eol);
    out += "\twhile( !animDone( ANIMCHANNEL_TORSO, 4 ) ) { waitFrame(); }";
    out.append(eol);
    out += "\tfinishAction( \"melee_attack\" );";
    out.append(eol);
    out += "\tanimState( ANIMCHANNEL_TORSO, \"Torso_Idle\", 4 );";
    out.append(eol);
  }
  else if (stateName == "Torso_RangeAttack")
  {
    out += "\tplayAnim( ANIMCHANNEL_TORSO, \"range_attack1\" );";
    out.append(eol);
    out += "\twhile( !animDone( ANIMCHANNEL_TORSO, 4 ) ) { waitFrame(); }";
    out.append(eol);
    out += "\tfinishAction( \"range_attack\" );";
    out.append(eol);
    out += "\tanimState( ANIMCHANNEL_TORSO, \"Torso_Idle\", 4 );";
    out.append(eol);
  }
  else if (stateName == "Legs_Idle")
  {
    out += "\tplayCycle( ANIMCHANNEL_LEGS, \"idle\" );";
    out.append(eol);
    out += "\teachFrame {";
    out.append(eol);
    out += "\t\tif ( AI_FORWARD ) { animState( ANIMCHANNEL_LEGS, \"Legs_Walk\", 4 ); }";
    out.append(eol);
    out += "\t}";
    out.append(eol);
  }
  else if (stateName == "Legs_Walk")
  {
    out += "\tplayCycle( ANIMCHANNEL_LEGS, \"walk\" );";
    out.append(eol);
    out += "\teachFrame {";
    out.append(eol);
    out += "\t\tif ( !AI_FORWARD ) { animState( ANIMCHANNEL_LEGS, \"Legs_Idle\", 4 ); }";
    out.append(eol);
    out += "\t\tif ( AI_RUN ) { animState( ANIMCHANNEL_LEGS, \"Legs_Run\", 4 ); }";
    out.append(eol);
    out += "\t}";
    out.append(eol);
  }
  else if (stateName == "Legs_Run")
  {
    out += "\tplayCycle( ANIMCHANNEL_LEGS, \"run\" );";
    out.append(eol);
    out += "\teachFrame {";
    out.append(eol);
    out += "\t\tif ( !AI_FORWARD ) { animState( ANIMCHANNEL_LEGS, \"Legs_Idle\", 4 ); }";
    out.append(eol);
    out += "\t\tif ( !AI_RUN ) { animState( ANIMCHANNEL_LEGS, \"Legs_Walk\", 4 ); }";
    out.append(eol);
    out += "\t}";
    out.append(eol);
  }
  else
  {
    out += "\twaitFrame();";
    out.append(eol);
  }

  out += "}";
  out.append(eol);
}

} // namespace

std::string computeScriptBodyHash(const std::string_view body)
{
  const auto normalized = normalizeForHash(body);
  uint32_t hash = 2166136261u;
  for (const unsigned char c : normalized)
  {
    hash ^= c;
    hash *= 16777619u;
  }
  return fmt::format("{:08x}", hash);
}

std::optional<ScriptStamp> scriptStamp(const std::string_view scriptText)
{
  const auto firstNl = scriptText.find('\n');
  auto firstLine =
    (firstNl != std::string_view::npos) ? scriptText.substr(0u, firstNl) : scriptText;
  if (!firstLine.empty() && firstLine.back() == '\r')
  {
    firstLine.remove_suffix(1u);
  }

  constexpr auto prefix = std::string_view{"/* sinkbroom-script v"};
  if (!firstLine.starts_with(prefix))
  {
    return std::nullopt;
  }

  const auto hashMarker = firstLine.find("hash:");
  const auto closeMarker = firstLine.find("*/");
  if (
    hashMarker == std::string_view::npos || closeMarker == std::string_view::npos
    || hashMarker >= closeMarker)
  {
    return std::nullopt;
  }

  const auto versionStr = firstLine.substr(prefix.size(), hashMarker - prefix.size());
  int version = 1;
  try
  {
    version = std::stoi(std::string{versionStr});
  }
  catch (...)
  {
    return std::nullopt;
  }

  auto hashView = firstLine.substr(
    hashMarker + std::string_view{"hash:"}.size(),
    closeMarker - (hashMarker + std::string_view{"hash:"}.size()));
  while (!hashView.empty() && (hashView.back() == ' ' || hashView.back() == '\t'))
  {
    hashView.remove_suffix(1u);
  }
  if (hashView.size() != 8u)
  {
    return std::nullopt;
  }

  return ScriptStamp{version, std::string{hashView}};
}

bool scriptIsUnmodifiedGenerated(const std::string_view scriptText)
{
  const auto stamp = scriptStamp(scriptText);
  if (!stamp)
  {
    return false;
  }
  const auto firstNl = scriptText.find('\n');
  if (firstNl == std::string_view::npos)
  {
    return false;
  }
  const auto body = scriptText.substr(firstNl + 1u);
  return kdl::ci::str_is_equal(computeScriptBodyHash(body), stamp->hashHex);
}

GeneratedScript writeMonsterScript(
  const EntityBlueprint& blueprint,
  const EntityCapabilityCatalog& catalog,
  const std::string_view eol)
{
  const auto objName = sanitizeScriptIdentifier(
    !blueprint.script.objectName.empty() ? blueprint.script.objectName : blueprint.name);
  auto baseObject = !blueprint.script.baseObject.empty()
                      ? sanitizeScriptIdentifier(blueprint.script.baseObject)
                      : std::string{"monster_base"};

  std::string moveType = "MOVETYPE_ANIM";
  auto requiredAnims = std::vector<std::string>{};
  auto fields = std::vector<std::string>{};
  auto initLines = std::vector<std::string>{};
  auto torsoStates = std::vector<std::string>{};
  auto legsStates = std::vector<std::string>{};
  auto helperMethods = std::vector<std::string>{};
  bool hasMelee = false;
  bool hasRanged = false;
  bool isFlying = false;

  for (const auto& capId : blueprint.capabilities)
  {
    if (kdl::ci::str_is_equal(capId, "combat.melee"))
    {
      hasMelee = true;
    }
    if (kdl::ci::str_is_equal(capId, "combat.ranged"))
    {
      hasRanged = true;
    }
    if (kdl::ci::str_is_equal(capId, "move.fly"))
    {
      isFlying = true;
    }

    const auto* cap = catalog.find(capId);
    if (cap == nullptr || !cap->script)
    {
      continue;
    }
    const auto& cs = *cap->script;
    if (!cs.moveType.empty())
    {
      moveType = cs.moveType;
    }
    if (!cs.baseObject.empty() && blueprint.script.baseObject.empty())
    {
      baseObject = sanitizeScriptIdentifier(cs.baseObject);
    }
    for (const auto& a : cs.requiredAnims)
    {
      appendUnique(requiredAnims, a);
    }
    for (const auto& f : cs.fields)
    {
      appendUnique(fields, f);
    }
    for (const auto& l : cs.initLines)
    {
      appendUnique(initLines, l);
    }
    for (const auto& s : cs.torsoStates)
    {
      appendUnique(torsoStates, s);
    }
    for (const auto& s : cs.legsStates)
    {
      appendUnique(legsStates, s);
    }
    for (const auto& h : cs.helperMethods)
    {
      appendUnique(helperMethods, h);
    }
  }

  if (torsoStates.empty())
  {
    torsoStates.push_back("Torso_Idle");
    appendUnique(requiredAnims, "idle");
  }

  std::string body;
  body += fmt::format("object {} : {} {{", objName, baseObject);
  body.append(eol);

  for (const auto& field : fields)
  {
    body += fmt::format("\t{};", field);
    body.append(eol);
  }
  if (!fields.empty())
  {
    body.append(eol);
  }

  body += "\tvoid\tinit();";
  body.append(eol);
  body += "\tvoid\tstate_Begin();";
  body.append(eol);
  body += "\tvoid\tstate_Idle();";
  body.append(eol);
  if (hasMelee || hasRanged)
  {
    body += "\tvoid\tcombat_attack();";
    body.append(eol);
  }
  for (const auto& s : torsoStates)
  {
    body += fmt::format("\tvoid\t{}();", s);
    body.append(eol);
  }
  for (const auto& s : legsStates)
  {
    body += fmt::format("\tvoid\t{}();", s);
    body.append(eol);
  }
  for (const auto& h : helperMethods)
  {
    body += fmt::format("\t{};", h);
    body.append(eol);
  }
  body += "};";
  body.append(eol);
  body.append(eol);

  // init()
  body += fmt::format("void {}::init() {{", objName);
  body.append(eol);
  body += fmt::format("\tsetMoveType( {} );", moveType);
  body.append(eol);
  if (isFlying)
  {
    body += "\tsetState( \"state_Begin\" );";
    body.append(eol);
  }
  else
  {
    body += "\tanimState( ANIMCHANNEL_TORSO, \"Torso_Idle\", 0 );";
    body.append(eol);
    if (!legsStates.empty())
    {
      body += "\tanimState( ANIMCHANNEL_LEGS, \"Legs_Idle\", 0 );";
      body.append(eol);
    }
    body += "\tsetState( \"state_Begin\" );";
    body.append(eol);
  }
  for (const auto& line : initLines)
  {
    body += fmt::format("\t{}", line);
    body.append(eol);
  }
  body += "}";
  body.append(eol);
  body.append(eol);

  // state_Begin()
  body += fmt::format("void {}::state_Begin() {{", objName);
  body.append(eol);
  body += "\tanimState( ANIMCHANNEL_TORSO, \"Torso_Idle\", 0 );";
  body.append(eol);
  if (!legsStates.empty())
  {
    body += "\tanimState( ANIMCHANNEL_LEGS, \"Legs_Idle\", 0 );";
    body.append(eol);
  }
  body += "\tmonster_begin();";
  body.append(eol);
  body += "\tsetState( \"state_Idle\" );";
  body.append(eol);
  body += "}";
  body.append(eol);
  body.append(eol);

  // state_Idle()
  body += fmt::format("void {}::state_Idle() {{", objName);
  body.append(eol);
  body += "\twait_for_enemy();";
  body.append(eol);
  if (hasMelee || hasRanged)
  {
    body += "\tsetState( \"combat_attack\" );";
    body.append(eol);
  }
  else
  {
    body += "\tsetState( \"state_Combat\" );";
    body.append(eol);
  }
  body += "}";
  body.append(eol);

  if (hasMelee || hasRanged)
  {
    body.append(eol);
    body += fmt::format("void {}::combat_attack() {{", objName);
    body.append(eol);
    if (hasMelee)
    {
      body += "\tif ( testMeleeAttack() ) {";
      body.append(eol);
      body += "\t\tfaceEnemy();";
      body.append(eol);
      body += "\t\tanimState( ANIMCHANNEL_TORSO, \"Torso_MeleeAttack\", 4 );";
      body.append(eol);
      body += "\t\twaitAction( \"melee_attack\" );";
      body.append(eol);
      body += "\t}";
      body.append(eol);
    }
    if (hasRanged)
    {
      body += "\tif ( canHitEnemyFromAnim( \"range_attack1\" ) ) {";
      body.append(eol);
      body += "\t\tfaceEnemy();";
      body.append(eol);
      body += "\t\tanimState( ANIMCHANNEL_TORSO, \"Torso_RangeAttack\", 4 );";
      body.append(eol);
      body += "\t\twaitAction( \"range_attack\" );";
      body.append(eol);
      body += "\t}";
      body.append(eol);
    }
    body += "\tsetState( \"state_Combat\" );";
    body.append(eol);
    body += "}";
    body.append(eol);
  }

  for (const auto& s : torsoStates)
  {
    body.append(eol);
    emitStateBody(body, objName, s, eol);
  }
  for (const auto& s : legsStates)
  {
    body.append(eol);
    emitStateBody(body, objName, s, eol);
  }

  const auto hash = computeScriptBodyHash(body);
  const auto fullText =
    fmt::format("/* sinkbroom-script v1 hash:{} */{}{}", hash, eol, body);

  return GeneratedScript{fullText, std::move(requiredAnims)};
}

std::optional<ScriptBalanceIssue> checkScriptBalance(const std::string_view scriptText)
{
  struct OpenToken
  {
    char ch;
    size_t line;
  };

  auto stack = std::vector<OpenToken>{};
  size_t line = 1u;
  size_t i = 0u;

  while (i < scriptText.size())
  {
    const char c = scriptText[i];
    if (c == '\n')
    {
      ++line;
      ++i;
      continue;
    }

    // Line comment
    if (c == '/' && i + 1u < scriptText.size() && scriptText[i + 1u] == '/')
    {
      i += 2u;
      while (i < scriptText.size() && scriptText[i] != '\n')
      {
        ++i;
      }
      continue;
    }

    // Block comment
    if (c == '/' && i + 1u < scriptText.size() && scriptText[i + 1u] == '*')
    {
      const auto startLine = line;
      i += 2u;
      bool closed = false;
      while (i < scriptText.size())
      {
        if (scriptText[i] == '\n')
        {
          ++line;
        }
        if (scriptText[i] == '*' && i + 1u < scriptText.size() && scriptText[i + 1u] == '/')
        {
          i += 2u;
          closed = true;
          break;
        }
        ++i;
      }
      if (!closed)
      {
        return ScriptBalanceIssue{startLine, "Unclosed block comment '/*'"};
      }
      continue;
    }

    // String literal
    if (c == '"')
    {
      const auto startLine = line;
      ++i;
      bool closed = false;
      while (i < scriptText.size())
      {
        if (scriptText[i] == '\\' && i + 1u < scriptText.size())
        {
          if (scriptText[i + 1u] == '\n')
          {
            ++line;
          }
          i += 2u;
        }
        else if (scriptText[i] == '"')
        {
          ++i;
          closed = true;
          break;
        }
        else if (scriptText[i] == '\n')
        {
          return ScriptBalanceIssue{startLine, "Unterminated string literal"};
        }
        else
        {
          ++i;
        }
      }
      if (!closed)
      {
        return ScriptBalanceIssue{startLine, "Unterminated string literal"};
      }
      continue;
    }

    if (c == '{' || c == '(')
    {
      stack.push_back(OpenToken{c, line});
    }
    else if (c == '}' || c == ')')
    {
      const char expected = (c == '}') ? '{' : '(';
      if (stack.empty())
      {
        return ScriptBalanceIssue{line, fmt::format("Unexpected closing '{}'", c)};
      }
      if (stack.back().ch != expected)
      {
        return ScriptBalanceIssue{
          line,
          fmt::format(
            "Mismatched closing '{}' (expected closing for '{}' from line {})",
            c,
            stack.back().ch,
            stack.back().line)};
      }
      stack.pop_back();
    }

    ++i;
  }

  if (!stack.empty())
  {
    return ScriptBalanceIssue{
      stack.back().line, fmt::format("Unclosed '{}'", stack.back().ch)};
  }

  return std::nullopt;
}

} // namespace tb::mdl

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

#include "mdl/EntityBlueprint.h"
#include "mdl/EntityCapabilityCatalog.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tb::mdl
{

struct GeneratedScript
{
  std::string text;
  std::vector<std::string> requiredAnims;

  bool operator==(const GeneratedScript&) const = default;
};

struct ScriptStamp
{
  int version = 1;
  std::string hashHex;

  bool operator==(const ScriptStamp&) const = default;
};

struct ScriptBalanceIssue
{
  size_t line = 1;
  std::string message;

  bool operator==(const ScriptBalanceIssue&) const = default;
};

/** Generates a complete Doom 3 monster/AI script object from the blueprint and selected
 * capabilities, stamped with a leading sinkbroom-script v1 hash header comment. */
GeneratedScript writeMonsterScript(
  const EntityBlueprint& blueprint,
  const EntityCapabilityCatalog& catalog,
  std::string_view eol = "\n");

/** Computes the FNV-1a 32-bit lowercase 8-char hex hash over a normalized script body. */
std::string computeScriptBodyHash(std::string_view body);

/** Parses the leading sinkbroom-script v1 hash header comment if present. */
std::optional<ScriptStamp> scriptStamp(std::string_view scriptText);

/** Returns true iff `scriptText` has a valid sinkbroom stamp whose hash matches the
 * normalized body following the stamp line. */
bool scriptIsUnmodifiedGenerated(std::string_view scriptText);

/** Checks balanced braces `{}`, parens `()`, and quotes `""` (ignoring line and block
 * comments). Returns std::nullopt when balanced. */
std::optional<ScriptBalanceIssue> checkScriptBalance(std::string_view scriptText);

} // namespace tb::mdl

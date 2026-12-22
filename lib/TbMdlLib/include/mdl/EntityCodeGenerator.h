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
#include "mdl/EntityAssetIndex.h"
#include "mdl/EntityBlueprint.h"
#include "mdl/EntityCapabilityCatalog.h"
#include "mdl/EntityFgdCollection.h"

#include <string>
#include <vector>

namespace tb::mdl
{

enum class CodeProblemSeverity
{
  Warning,
  Error,
};

struct CodeProblem
{
  CodeProblemSeverity severity = CodeProblemSeverity::Warning;
  std::string field;
  std::string message;

  bool operator==(const CodeProblem&) const = default;
};

struct EntityCodeContext
{
  const EntityCapabilityCatalog* catalog = nullptr;
  const EntityAssetIndex* assetIndex = nullptr;
  const EntityFgdCollection* collection = nullptr;
  Color defaultColor = RgbaF{0.6f, 0.6f, 0.6f, 1.0f};
  std::string eol = "\n";
};

struct GeneratedEntityCode
{
  std::string fgdMeta;
  std::string fgdClass;
  std::string def;
  std::string script;
  std::vector<std::string> requiredAnims;
  std::vector<CodeProblem> problems;
};

/** Generates live preview code for FGD, `.def`, and `.script`, plus validation problems
 * (invalid name, missing required capability keys, unbalanced script, missing model
 * animations, etc.). */
GeneratedEntityCode generateEntityCode(
  const EntityBlueprint& blueprint, const EntityCodeContext& context);

} // namespace tb::mdl

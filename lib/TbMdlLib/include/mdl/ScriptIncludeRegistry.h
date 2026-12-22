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

#include <string>
#include <string_view>
#include <vector>

namespace tb::mdl
{

enum class ScriptRegistration
{
  DoomMain,
  ModMain,
  Manual,
};

/** Extracts all `#include "..."` paths in appearance order from an idTech 4 script. */
std::vector<std::string> parseScriptIncludes(std::string_view scriptText);

/** Ensures `#include "<includePath>"` is present in `scriptText`, inserting after the
 * last top-level `#include` before `beforeSymbol` (default `"doom_main"`). No-op if
 * already present (case-insensitive, slash-normalized). */
std::string withScriptInclude(
  std::string_view scriptText,
  std::string_view includePath,
  std::string_view beforeSymbol = "doom_main",
  std::string_view eol = "\n");

/** Removes `#include "<includePath>"` lines matching `includePath` (case-insensitive,
 * slash-normalized). */
std::string withoutScriptInclude(
  std::string_view scriptText,
  std::string_view includePath,
  std::string_view eol = "\n");

/** Ensures `#include "<includePath>"` is present in a script aggregator file, placing it
 * after any `#include` listed in `orderedDependencies` (so base script objects are
 * included before derived ones). */
std::string withAggregatorInclude(
  std::string_view aggregatorText,
  std::string_view includePath,
  const std::vector<std::string>& orderedDependencies = {},
  std::string_view eol = "\n");

} // namespace tb::mdl

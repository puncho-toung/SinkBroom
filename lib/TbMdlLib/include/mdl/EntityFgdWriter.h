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

#include <string>
#include <string_view>

namespace tb::mdl
{

enum class NewCollectionMode
{
  Overlay,
  StandaloneFork,
  Empty,
};

/** Writes a `// @sinkbroom v1 ...` metadata comment line if the blueprint carries
 * capabilities, defFile, scriptFile, or non-Inherit script mode; otherwise empty string.
 */
std::string writeFgdMetadata(const EntityBlueprint& blueprint);

/** Formats an EntityBlueprint as an FGD `@PointClass`/`@SolidClass`/`@BaseClass` block.
 */
std::string writeFgdClass(
  const EntityBlueprint& blueprint, std::string_view eol = "\n");

/** Formats optional `// @sinkbroom v1 ...` metadata followed by the FGD class block. */
std::string writeFgdClassWithMetadata(
  const EntityBlueprint& blueprint, std::string_view eol = "\n");

/** Generates the initial text for a new user FGD collection file. */
std::string makeNewFgdCollectionText(
  NewCollectionMode mode,
  const std::string& includeRelativePath,
  const std::string& flattenedSourceText,
  std::string_view eol = "\n");

} // namespace tb::mdl

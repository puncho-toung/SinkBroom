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

#include "mdl/DeclTextDocument.h"
#include "mdl/EntityBlueprint.h"

#include <string>
#include <string_view>

namespace tb::mdl
{

/** Formats an EntityBlueprint as an idTech 4 `entityDef <name> { ... }` declaration. */
std::string writeEntityDef(
  const EntityBlueprint& blueprint, std::string_view eol = "\n");

/** Builds an EntityBlueprint from a parsed `Doom3EntityDef`. */
EntityBlueprint blueprintFromEntityDef(const Doom3EntityDef& def);

/** Merges fields and defaults from a parsed `Doom3EntityDef` into an existing
 * EntityBlueprint (e.g. when cloning an existing FGD entity so all used `.def` fields
 * are preserved). */
EntityBlueprint mergeEntityDefIntoBlueprint(
  EntityBlueprint base, const Doom3EntityDef& def);

} // namespace tb::mdl

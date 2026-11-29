/*
 Copyright (C) 2026 NecroGame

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

#include "mdl/Validator.h"

#include <memory>
#include <vector>

namespace tb::mdl
{
class EntityNode;
class Issue;
class Map;
class WorldNode;

/**
 * Phase 2C, SC3.12: a func_terrain kept as text because its rows were refused, and the TC4
 * diagnostics exact::terrain::Validate finds on one tile (cross-tile rules are the save
 * hook's whole-map Validate). One IssueType bit.
 */
class TerrainRowsValidator : public Validator
{
public:
  TerrainRowsValidator();

private:
  void doValidate(EntityNode& entityNode, std::vector<std::unique_ptr<Issue>>& issues)
    const override;
};

/**
 * Phase 2C, SC3.12: a terrain tile whose name is not its row name, and any other entity named
 * like a terrain tile (terrain_x...). One IssueType bit.
 */
class TerrainNameValidator : public Validator
{
public:
  TerrainNameValidator();

private:
  void doValidate(EntityNode& entityNode, std::vector<std::unique_ptr<Issue>>& issues)
    const override;
};

/**
 * Phase 2C, SC3.12 (WP3.11): the document's modelled AAS areas (M3.5'', six types summed) above
 * TerrainAreaBudgetSixTypes, the memory budget's share for the AAS. One IssueType bit.
 */
class TerrainBudgetValidator : public Validator
{
private:
  Map& m_map;

public:
  explicit TerrainBudgetValidator(Map& map);

private:
  void doValidate(WorldNode& worldNode, std::vector<std::unique_ptr<Issue>>& issues)
    const override;
};

} // namespace tb::mdl

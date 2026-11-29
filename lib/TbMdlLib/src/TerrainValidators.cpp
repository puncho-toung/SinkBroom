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

#include "mdl/TerrainValidators.h"

#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityProperties.h"
#include "mdl/Issue.h"
#include "mdl/Map.h"
#include "mdl/Map_Terrain.h"
#include "mdl/WorldNode.h"
#include "mdl/Terrain.h"
#include "mdl/TerrainNode.h"

#include "kd/result.h"

#include <fmt/format.h>

#include <string>

namespace tb::mdl
{
namespace
{
const auto RowsType = freeIssueType();
const auto NameType = freeIssueType();
const auto BudgetType = freeIssueType();

constexpr uint32_t MaxDiagnostics = 8;
} // namespace

TerrainRowsValidator::TerrainRowsValidator()
  : Validator{RowsType, "Terrain rows"}
{
}

void TerrainRowsValidator::doValidate(
  EntityNode& entityNode, std::vector<std::unique_ptr<Issue>>& issues) const
{
  if (const auto* terrainNode = asTerrainNode(&entityNode))
  {
    const auto& terrain = terrainNode->terrain();
    exact::terrain::Diag diags[MaxDiagnostics];
    const auto count = exact::terrain::Validate(
      &terrain.tile(), 1, exact::terrain::FoldParams{}, diags, MaxDiagnostics);
    for (uint32_t i = 0; i < count && i < MaxDiagnostics; ++i)
    {
      const auto& d = diags[i];
      issues.push_back(std::make_unique<Issue>(
        RowsType,
        entityNode,
        fmt::format(
          "{}: {} (span {}, sample {}, stroke {}, a {}, b {})",
          terrain.name(),
          exact::terrain::DiagWord(d.code),
          d.spanId,
          d.sampleId,
          d.generation,
          d.a,
          d.b)));
    }
    if (count > MaxDiagnostics)
    {
      issues.push_back(std::make_unique<Issue>(
        RowsType,
        entityNode,
        fmt::format(
          "{}: {} more terrain diagnostics", terrain.name(), count - MaxDiagnostics)));
    }
  }
  else if (entityNode.entity().classname() == Terrain::Classname)
  {
    auto message = std::string{"kept as text"};
    Terrain::decode(entityNode.entity().properties(), &message);
    issues.push_back(std::make_unique<Issue>(
      RowsType,
      entityNode,
      fmt::format("{} is not a terrain tile: {}", entityNode.name(), message)));
  }
}

TerrainNameValidator::TerrainNameValidator()
  : Validator{NameType, "Terrain tile names"}
{
}

void TerrainNameValidator::doValidate(
  EntityNode& entityNode, std::vector<std::unique_ptr<Issue>>& issues) const
{
  const auto* name = entityNode.entity().property(Terrain::NameKey);
  if (const auto* terrainNode = asTerrainNode(&entityNode))
  {
    const auto& rowName = terrainNode->terrain().name();
    if (name == nullptr || *name != rowName)
    {
      issues.push_back(std::make_unique<Issue>(
        NameType,
        entityNode,
        fmt::format("The terrain tile {} is saved under its row name", rowName)));
    }
  }
  else if (
    name != nullptr && name->starts_with("terrain_x")
    && entityNode.entity().classname() != Terrain::Classname)
  {
    issues.push_back(std::make_unique<Issue>(
      NameType,
      entityNode,
      fmt::format("{} is named like a terrain tile", entityNode.name())));
  }
}

TerrainBudgetValidator::TerrainBudgetValidator(Map& map)
  : Validator{BudgetType, "Terrain budget"}
  , m_map{map}
{
}

void TerrainBudgetValidator::doValidate(
  WorldNode& worldNode, std::vector<std::unique_ptr<Issue>>& issues) const
{
  auto& budget = m_map.terrainBudget();
  budget.sync(worldNode);
  const auto areas = budget.modelledAreas(TerrainAreaModels[1]);
  if (budget.tiles() > 0 && areas > TerrainAreaBudgetSixTypes)
  {
    issues.push_back(std::make_unique<Issue>(
      BudgetType,
      worldNode,
      fmt::format(
        "Terrain: about {:.0f} AAS areas over six types (model), above the {:.0f} the memory "
        "budget leaves the AAS",
        areas,
        TerrainAreaBudgetSixTypes)));
  }
}

} // namespace tb::mdl

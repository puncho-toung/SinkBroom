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

#include "mdl/TerrainStrokeCommand.h"

#include <algorithm>
#include <unordered_set>

namespace tb::mdl
{

TerrainStrokeCommand::TerrainStrokeCommand(
  std::string name, std::vector<std::pair<Node*, NodeContents>> nodes, const uint32_t strokeId)
  : SwapNodeContentsCommand{std::move(name), std::move(nodes)}
  , m_strokeId{strokeId}
{
}

TerrainStrokeCommand::~TerrainStrokeCommand() = default;

uint32_t TerrainStrokeCommand::strokeId() const
{
  return m_strokeId;
}

bool TerrainStrokeCommand::doCollateWith(UndoableCommand& command)
{
  auto* other = dynamic_cast<TerrainStrokeCommand*>(&command);
  if (!other || other->m_strokeId != m_strokeId)
  {
    return false;
  }

  // Both commands were performed, so each holds the images from before it ran. This one is
  // older: its images win; a tile only the newer dab touched keeps the newer command's image,
  // which is still the image from before the stroke.
  auto mine = std::unordered_set<Node*>{};
  for (const auto& entry : m_nodes)
  {
    mine.insert(entry.first);
  }
  for (auto& entry : other->m_nodes)
  {
    if (!mine.contains(entry.first))
    {
      m_nodes.push_back(std::move(entry));
    }
  }
  return true;
}

} // namespace tb::mdl

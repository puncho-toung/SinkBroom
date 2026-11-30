/*
 Copyright (C) 2010 Kristian Duske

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

#include "ui/MoveObjectsTool.h"

#include "base/Logger.h"
#include "mdl/Grid.h"
#include "mdl/Map.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Terrain.h"
#include "mdl/TerrainNode.h"
#include "mdl/TransactionScope.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "vm/bbox.h"

#include <algorithm>
#include <cassert>

namespace tb::ui
{

MoveObjectsTool::MoveObjectsTool(MapDocument& document)
  : Tool{true}
  , m_document{document}
{
}

const mdl::Grid& MoveObjectsTool::grid() const
{
  return m_document.map().grid();
}

bool MoveObjectsTool::movesTerrainTiles() const
{
  // a pending duplicate leaves every tile out (Fable w2 F3)
  return !m_duplicateObjects && mdl::selectionHasTerrainTiles(m_document.map());
}

bool MoveObjectsTool::startMove(const InputState& inputState)
{
  auto& map = m_document.map();

  if (!map.selection().brushFaces.empty())
  {
    return false;
  }

  map.startTransaction(
    duplicateObjects(inputState) ? "Duplicate Objects" : "Move Objects",
    mdl::TransactionScope::LongRunning);
  m_duplicateObjects = duplicateObjects(inputState);
  if (
    !m_duplicateObjects && mdl::selectionHasTerrainTiles(map)
    && std::ranges::any_of(
      map.selection().nodes, [](const auto* node) { return !mdl::asTerrainNode(node); }))
  {
    // Phase 2C (Fable w2 F3): said once a drag
    map.logger().info()
      << "The selection holds terrain tiles: it moves by whole tiles (1024 units) in X and Y";
  }
  return true;
}

MoveObjectsTool::MoveResult MoveObjectsTool::move(
  const InputState&, const vm::vec3d& delta)
{
  auto& map = m_document.map();

  const auto& worldBounds = map.worldBounds();
  const auto bounds = map.selectionBounds();
  if (!bounds)
  {
    return MoveResult::Cancel;
  }

  if (!worldBounds.contains(bounds->translate(delta)))
  {
    return MoveResult::Deny;
  }

  if (m_duplicateObjects)
  {
    m_duplicateObjects = false;
    duplicateSelectedNodes(map);
    // Phase 2C (Fable w2 F2): a tile is never duplicated; never drag the original instead
    if (!mdl::terrainDuplicateMayMove(map))
    {
      return MoveResult::Cancel;
    }
  }

  return translateSelection(map, delta) ? MoveResult::Continue : MoveResult::Deny;
}

void MoveObjectsTool::endMove(const InputState&)
{
  m_document.map().commitTransaction();
}

void MoveObjectsTool::cancelMove()
{
  m_document.map().cancelTransaction();
}

bool MoveObjectsTool::duplicateObjects(const InputState& inputState) const
{
  return inputState.modifierKeysDown(ModifierKeys::CtrlCmd);
}

} // namespace tb::ui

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

#include "base/Macros.h"
#include "mdl/SwapNodeContentsCommand.h"

#include <cstdint>
#include <string>
#include <vector>

namespace tb::mdl
{

/**
 * One dab (or the commit-time fit) of a terrain stroke (Phase 2C, SC3.3): swaps the entities
 * of the touched tiles, each carrying a new immutable Terrain. Collation both ways: it
 * collates only with a stroke command of the same strokeId (merging the older images of tiles
 * the earlier dabs did not touch), and SwapNodeContentsCommand never collates with it, so
 * "two strokes" or "move a tile, then raise within a second" stay separate undo steps.
 */
class TerrainStrokeCommand : public SwapNodeContentsCommand
{
private:
  uint32_t m_strokeId;

public:
  TerrainStrokeCommand(
    std::string name, std::vector<std::pair<Node*, NodeContents>> nodes, uint32_t strokeId);
  ~TerrainStrokeCommand() override;

  uint32_t strokeId() const;

  bool doCollateWith(UndoableCommand& command) override;

  deleteCopyAndMove(TerrainStrokeCommand);
};

} // namespace tb::mdl

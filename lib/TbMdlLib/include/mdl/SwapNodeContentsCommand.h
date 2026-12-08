/*
 Copyright (C) 2020 Kristian Duske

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
#include "mdl/CompactBrushState.h"
#include "mdl/NodeContents.h"
#include "mdl/UpdateLinkedGroupsCommandBase.h"

#include <optional>
#include <string>
#include <vector>

namespace tb::mdl
{
class Node;
class BrushNode;

/**
 * ES U / D16: compact transform swap record for non-lossless moves, rotations, scales,
 * shears and flips. On initial Do, swaps `initialNewBrush` into `brushNode` and drops it
 * so zero BrushGeometry stays on the undo stack; on Undo/Redo, re-clips from the compact
 * face state in parallel via map.taskManager().
 */
struct CompactTransformSwap
{
  BrushNode* brushNode = nullptr;
  CompactBrushState state;
  std::optional<Brush> initialNewBrush;
};

class SwapNodeContentsCommand : public UpdateLinkedGroupsCommandBase
{
protected:
  std::vector<std::pair<Node*, NodeContents>> m_nodes;
  // ES S3: brushes whose large move stores a compact translation record swapped in place,
  // instead of a whole-brush copy in m_nodes. Same command, swapped in the same batch.
  std::vector<std::pair<BrushNode*, CompactBrushState>> m_compactNodes;
  // ES U / D16: general compact transform records (rotate/scale/shear/flip/non-lossless
  // move) that swap face state and re-clip in parallel on undo/redo.
  std::vector<CompactTransformSwap> m_compactTransformNodes;

public:
  SwapNodeContentsCommand(
    std::string name,
    std::vector<std::pair<Node*, NodeContents>> nodes,
    std::vector<std::pair<BrushNode*, CompactBrushState>> compactNodes = {},
    std::vector<CompactTransformSwap> compactTransformNodes = {});
  ~SwapNodeContentsCommand() override;

  bool doPerformDo(Map& map) override;
  bool doPerformUndo(Map& map) override;

  bool doCollateWith(UndoableCommand& command) override;

  deleteCopyAndMove(SwapNodeContentsCommand);
};

} // namespace tb::mdl

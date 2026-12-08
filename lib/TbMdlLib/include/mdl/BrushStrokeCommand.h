/*
 Copyright (C) 2026 Kristian Duske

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
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/UpdateLinkedGroupsCommandBase.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tb::mdl
{
class BrushNode;
class Map;

/**
 * Coalescing compact-undo command for multi-step sculpt and paint strokes (ES B6).
 *
 * Across a drag with a matching non-zero strokeId, touched brushes' initial pre-stroke
 * faces (without Polyhedron storage or AssetReferences) are captured once on first
 * touch. Subsequent steps update the live scene nodes while discarding intermediate
 * history, keeping stroke undo memory O(distinct touched brushes).
 */
class BrushStrokeCommand : public UpdateLinkedGroupsCommandBase
{
public:
  struct StrokeEntry
  {
    BrushNode* brushNode = nullptr;
    std::vector<BrushFace> storedFaces;
    std::optional<Brush> pendingBrush;
  };

private:
  uint64_t m_strokeId = 0u;
  std::vector<StrokeEntry> m_entries;
  std::unordered_map<BrushNode*, size_t> m_entryIndex;

public:
  BrushStrokeCommand(
    std::string name,
    uint64_t strokeId,
    std::vector<std::pair<BrushNode*, Brush>> updatedBrushes);
  ~BrushStrokeCommand() override;

  uint64_t strokeId() const;
  size_t entryCount() const;

  bool doPerformDo(Map& map) override;
  bool doPerformUndo(Map& map) override;
  bool doCollateWith(UndoableCommand& command) override;

private:
  bool doSwapFaces(Map& map);

  deleteCopyAndMove(BrushStrokeCommand);
};

} // namespace tb::mdl

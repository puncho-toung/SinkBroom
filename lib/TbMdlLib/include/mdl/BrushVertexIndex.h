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

#include "vm/bbox.h"
#include "vm/vec.h"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace tb::mdl
{
class BrushNode;
class Node;
class WorldNode;

/**
 * Lazy-built incremental spatial index from 1-unit lattice cells to the BrushNodes that
 * own a vertex in that cell (ES Piece V).
 *
 * When unbuilt, all incremental hooks are O(1) no-ops so ordinary maps without vertex
 * queries pay zero memory or update cost. Calling ensureBuilt() populates the index once
 * from the world tree; subsequent edits maintain affected brushes incrementally.
 */
class BrushVertexIndex
{
public:
  struct CellCoord
  {
    int64_t x = 0;
    int64_t y = 0;
    int64_t z = 0;

    bool operator==(const CellCoord& other) const = default;
  };

  struct CellCoordHash
  {
    size_t operator()(const CellCoord& c) const noexcept;
  };

  struct VertexCluster
  {
    vm::vec3d position;
    std::vector<BrushNode*> brushes;
    bool sharedWithUnselected = false;
  };

private:
  bool m_built = false;
  std::unordered_map<CellCoord, std::vector<BrushNode*>, CellCoordHash> m_cells;

public:
  BrushVertexIndex() = default;

  bool isBuilt() const;
  size_t cellCount() const;

  void ensureBuilt(const WorldNode& worldNode);
  void clear();

  void onNodesAdded(const std::vector<Node*>& nodes);
  void onNodesWillBeRemoved(const std::vector<Node*>& nodes);
  void onNodesWillChange(const std::vector<Node*>& nodes);
  void onNodesDidChange(const std::vector<Node*>& nodes);

  std::vector<BrushNode*> findBrushesAtVertex(
    const vm::vec3d& position, double epsilon = 0.01) const;

  bool isVertexSharedWithUnselected(
    const vm::vec3d& position, double epsilon = 0.01) const;

  std::vector<VertexCluster> queryVerticesInBounds(
    const WorldNode& worldNode, const vm::bbox3d& bounds, double epsilon = 0.01) const;

private:
  void insertBrush(BrushNode& brushNode);
  void removeBrush(BrushNode& brushNode);
};

} // namespace tb::mdl

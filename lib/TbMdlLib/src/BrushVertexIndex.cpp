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

#include "mdl/BrushVertexIndex.h"

#include "mdl/Brush.h"
#include "mdl/BrushNode.h"
#include "mdl/EntityNode.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/Node.h"
#include "mdl/PatchNode.h"
#include "mdl/WorldNode.h"

#include "kd/overload.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace tb::mdl
{
namespace
{

constexpr double CellBoundaryPad = 1e-6;

BrushVertexIndex::CellCoord cellOf(const vm::vec3d& p)
{
  return {
    static_cast<int64_t>(std::floor(p.x())),
    static_cast<int64_t>(std::floor(p.y())),
    static_cast<int64_t>(std::floor(p.z()))};
}

bool cellLess(const BrushVertexIndex::CellCoord& a, const BrushVertexIndex::CellCoord& b)
{
  if (a.x != b.x)
  {
    return a.x < b.x;
  }
  if (a.y != b.y)
  {
    return a.y < b.y;
  }
  return a.z < b.z;
}

void collectUniqueBrushCells(
  const BrushNode& brushNode, std::vector<BrushVertexIndex::CellCoord>& outCells)
{
  outCells.clear();
  const auto& verts = brushNode.brush().vertices();
  outCells.reserve(verts.size());
  for (const auto* vertex : verts)
  {
    outCells.push_back(cellOf(vertex->position()));
  }
  std::ranges::sort(outCells, cellLess);
  const auto [eraseBegin, eraseEnd] = std::ranges::unique(outCells);
  outCells.erase(eraseBegin, eraseEnd);
}

} // namespace

size_t BrushVertexIndex::CellCoordHash::operator()(const CellCoord& c) const noexcept
{
  size_t h = static_cast<size_t>(c.x) * 73856093ULL;
  h ^= static_cast<size_t>(c.y) * 19349663ULL;
  h ^= static_cast<size_t>(c.z) * 83492791ULL;
  return h;
}

bool BrushVertexIndex::isBuilt() const
{
  return m_built;
}

size_t BrushVertexIndex::cellCount() const
{
  return m_cells.size();
}

void BrushVertexIndex::ensureBuilt(const WorldNode& worldNode)
{
  if (m_built)
  {
    return;
  }
  m_built = true;

  std::vector<CellCoord> tmpCells;
  worldNode.accept(kdl::overload(
    [](auto&& thisLambda, const WorldNode& world) { world.visitChildren(thisLambda); },
    [](auto&& thisLambda, const LayerNode& layer) { layer.visitChildren(thisLambda); },
    [](auto&& thisLambda, const GroupNode& group) { group.visitChildren(thisLambda); },
    [](auto&& thisLambda, const EntityNode& entity) { entity.visitChildren(thisLambda); },
    [&](const BrushNode& brushNode) {
      auto& mutableBrush = const_cast<BrushNode&>(brushNode);
      collectUniqueBrushCells(brushNode, tmpCells);
      for (const auto& cell : tmpCells)
      {
        m_cells[cell].push_back(&mutableBrush);
      }
    },
    [](const PatchNode&) {}));
}

void BrushVertexIndex::clear()
{
  m_cells.clear();
  m_built = false;
}

void BrushVertexIndex::onNodesAdded(const std::vector<Node*>& nodes)
{
  if (!m_built || nodes.empty())
  {
    return;
  }

  Node::visitAll(
    nodes,
    kdl::overload(
      [](auto&& thisLambda, WorldNode& world) { world.visitChildren(thisLambda); },
      [](auto&& thisLambda, LayerNode& layer) { layer.visitChildren(thisLambda); },
      [](auto&& thisLambda, GroupNode& group) { group.visitChildren(thisLambda); },
      [](auto&& thisLambda, EntityNode& entity) { entity.visitChildren(thisLambda); },
      [&](BrushNode& brushNode) { insertBrush(brushNode); },
      [](PatchNode&) {}));
}

void BrushVertexIndex::onNodesWillBeRemoved(const std::vector<Node*>& nodes)
{
  if (!m_built || nodes.empty())
  {
    return;
  }

  Node::visitAll(
    nodes,
    kdl::overload(
      [](auto&& thisLambda, WorldNode& world) { world.visitChildren(thisLambda); },
      [](auto&& thisLambda, LayerNode& layer) { layer.visitChildren(thisLambda); },
      [](auto&& thisLambda, GroupNode& group) { group.visitChildren(thisLambda); },
      [](auto&& thisLambda, EntityNode& entity) { entity.visitChildren(thisLambda); },
      [&](BrushNode& brushNode) { removeBrush(brushNode); },
      [](PatchNode&) {}));
}

void BrushVertexIndex::onNodesWillChange(const std::vector<Node*>& nodes)
{
  if (!m_built || nodes.empty())
  {
    return;
  }

  for (auto* node : nodes)
  {
    if (auto* brushNode = dynamic_cast<BrushNode*>(node))
    {
      removeBrush(*brushNode);
    }
  }
}

void BrushVertexIndex::onNodesDidChange(const std::vector<Node*>& nodes)
{
  if (!m_built || nodes.empty())
  {
    return;
  }

  for (auto* node : nodes)
  {
    if (auto* brushNode = dynamic_cast<BrushNode*>(node))
    {
      insertBrush(*brushNode);
    }
  }
}

std::vector<BrushNode*> BrushVertexIndex::findBrushesAtVertex(
  const vm::vec3d& position, const double epsilon) const
{
  if (!m_built)
  {
    return {};
  }

  const auto pad = std::max(epsilon, CellBoundaryPad);
  const auto minCell = cellOf(position - vm::vec3d::fill(pad));
  const auto maxCell = cellOf(position + vm::vec3d::fill(pad));

  auto seen = std::unordered_set<BrushNode*>{};
  auto result = std::vector<BrushNode*>{};

  for (int64_t x = minCell.x; x <= maxCell.x; ++x)
  {
    for (int64_t y = minCell.y; y <= maxCell.y; ++y)
    {
      for (int64_t z = minCell.z; z <= maxCell.z; ++z)
      {
        const auto it = m_cells.find(CellCoord{x, y, z});
        if (it == m_cells.end())
        {
          continue;
        }
        for (auto* brushNode : it->second)
        {
          if (seen.insert(brushNode).second && brushNode->brush().hasVertex(position, epsilon))
          {
            result.push_back(brushNode);
          }
        }
      }
    }
  }

  return result;
}

bool BrushVertexIndex::isVertexSharedWithUnselected(
  const vm::vec3d& position, const double epsilon) const
{
  for (const auto* brushNode : findBrushesAtVertex(position, epsilon))
  {
    if (!brushNode->selected())
    {
      return true;
    }
  }
  return false;
}

std::vector<BrushVertexIndex::VertexCluster> BrushVertexIndex::queryVerticesInBounds(
  const WorldNode& worldNode, const vm::bbox3d& bounds, const double epsilon) const
{
  if (!m_built)
  {
    const_cast<BrushVertexIndex*>(this)->ensureBuilt(worldNode);
  }

  auto clusters = std::vector<VertexCluster>{};
  auto clusterCells = std::unordered_map<CellCoord, std::vector<size_t>, CellCoordHash>{};
  const auto pad = std::max(epsilon, CellBoundaryPad);
  const auto queryBounds = bounds.expand(pad);

  for (auto* candidate : worldNode.nodeTree().find_intersectors(queryBounds))
  {
    auto* brushNode = dynamic_cast<BrushNode*>(candidate);
    if (!brushNode)
    {
      continue;
    }

    for (const auto* vertex : brushNode->brush().vertices())
    {
      const auto& pos = vertex->position();
      if (!bounds.contains(pos))
      {
        continue;
      }

      const auto minC = cellOf(pos - vm::vec3d::fill(pad));
      const auto maxC = cellOf(pos + vm::vec3d::fill(pad));
      bool alreadyClustered = false;
      for (int64_t cx = minC.x; cx <= maxC.x && !alreadyClustered; ++cx)
      {
        for (int64_t cy = minC.y; cy <= maxC.y && !alreadyClustered; ++cy)
        {
          for (int64_t cz = minC.z; cz <= maxC.z && !alreadyClustered; ++cz)
          {
            if (const auto it = clusterCells.find(CellCoord{cx, cy, cz});
                it != clusterCells.end())
            {
              for (const size_t idx : it->second)
              {
                if (vm::distance(clusters[idx].position, pos) <= epsilon)
                {
                  alreadyClustered = true;
                  break;
                }
              }
            }
          }
        }
      }
      if (alreadyClustered)
      {
        continue;
      }

      const size_t newIdx = clusters.size();
      clusterCells[cellOf(pos)].push_back(newIdx);
      auto cluster = VertexCluster{pos, findBrushesAtVertex(pos, epsilon), false};
      cluster.sharedWithUnselected = std::ranges::any_of(
        cluster.brushes, [](const auto* b) { return !b->selected(); });
      clusters.push_back(std::move(cluster));
    }
  }

  return clusters;
}

void BrushVertexIndex::insertBrush(BrushNode& brushNode)
{
  std::vector<CellCoord> cells;
  collectUniqueBrushCells(brushNode, cells);
  for (const auto& cell : cells)
  {
    m_cells[cell].push_back(&brushNode);
  }
}

void BrushVertexIndex::removeBrush(BrushNode& brushNode)
{
  std::vector<CellCoord> cells;
  collectUniqueBrushCells(brushNode, cells);
  for (const auto& cell : cells)
  {
    const auto it = m_cells.find(cell);
    if (it == m_cells.end())
    {
      continue;
    }
    auto& bucket = it->second;
    const auto entryIt = std::ranges::find(bucket, &brushNode);
    if (entryIt != bucket.end())
    {
      *entryIt = bucket.back();
      bucket.pop_back();
      if (bucket.empty())
      {
        m_cells.erase(it);
      }
    }
  }
}

} // namespace tb::mdl

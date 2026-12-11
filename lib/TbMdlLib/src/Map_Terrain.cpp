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

#include "mdl/Map_Terrain.h"

#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/TerrainGenerator.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"

#include "kd/result_fold.h"
#include "kd/task_manager.h"

#include "vm/vec.h"

#include <algorithm>
#include <atomic>
#include <functional>
#include <iterator>
#include <mutex>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace tb::mdl
{
namespace
{

class TerrainBrushBuilder
{
private:
  const TerrainGeneration& m_generation;
  const TerrainMaterials& m_materials;
  MapFormat m_format;
  vm::bbox3d m_worldBounds;
  const UvAttributes& m_uvAttributes;
  const SurfaceAttributes& m_surfaceAttributes;

public:
  TerrainBrushBuilder(
    const TerrainBuildParams& params,
    const TerrainGeneration& generation,
    const TerrainMaterials& materials)
    : m_generation{generation}
    , m_materials{materials}
    , m_format{params.format}
    , m_worldBounds{params.worldBounds}
    , m_uvAttributes{params.uvAttributes}
    , m_surfaceAttributes{params.surfaceAttributes}
  {
  }

  Result<std::vector<Brush>> buildRow(const int32_t row) const
  {
    auto brushes = std::vector<Result<Brush>>{};
    for (int32_t column = 0; column < m_generation.columns; ++column)
    {
      const auto index = size_t(row) * size_t(m_generation.columns) + size_t(column);
      if (!m_generation.cells.empty())
      {
        appendCellBrushes(m_generation.cells[index], row, column, false, brushes);
      }
      if (!m_generation.ceilingCells.empty())
      {
        appendCellBrushes(
          m_generation.ceilingCells[index], row, column, true, brushes);
      }
    }
    return std::move(brushes) | kdl::fold;
  }

private:
  void appendCellBrushes(
    const TerrainCell& cell,
    const int32_t row,
    const int32_t column,
    const bool inverted,
    std::vector<Result<Brush>>& brushes) const
  {
    const auto triangle = [&](const size_t t) {
      auto points = std::vector<vm::vec3d>{};
      const auto& corners = terrainTriangleCorners(cell.diagonal, t);
      for (size_t k = 0; k < 3; ++k)
      {
        points.emplace_back(
          m_generation.x + (column + corners[k][0]) * m_generation.cellSize,
          m_generation.y + (row + corners[k][1]) * m_generation.cellSize,
          cell.tops[t][k]);
      }
      return points;
    };
    const auto makeBrush = [&](const std::vector<vm::vec3d>& points, const bool steep) {
      return inverted ? buildInvertedBrush(points, double(m_generation.ceilingTop), steep)
                      : buildBrush(points, steep);
    };
    if (cell.flat())
    {
      // the first triangle with the second one's own corner put in between
      auto points = triangle(0);
      const auto others = triangle(1);
      points.insert(
        cell.diagonal == 0 ? points.end() : std::next(points.begin(), 2),
        cell.diagonal == 0 ? others[2] : others[1]);
      brushes.push_back(makeBrush(points, cell.steep[0]));
    }
    else
    {
      brushes.push_back(makeBrush(triangle(0), cell.steep[0]));
      brushes.push_back(makeBrush(triangle(1), cell.steep[1]));
    }
  }

  /** The solid from the bottom up to the given top, counter clockwise from above. */
  Result<Brush> buildBrush(const std::vector<vm::vec3d>& top, const bool steep) const
  {
    const auto down = [&](const vm::vec3d& point) {
      return vm::vec3d{point.x(), point.y(), double(m_generation.bottom)};
    };

    auto faces = std::vector<Result<BrushFace>>{};
    faces.reserve(top.size() + 2);
    faces.push_back(buildFace(
      top[0], top[2], top[1], steep ? m_materials.cliff : m_materials.ground, !steep));
    faces.push_back(
      buildFace(down(top[0]), down(top[1]), down(top[2]), m_materials.cliff, true));
    for (size_t i = 0; i < top.size(); ++i)
    {
      const auto& a = top[i];
      const auto& b = top[(i + 1) % top.size()];
      faces.push_back(buildFace(down(a), a, down(b), m_materials.cliff, false));
    }
    return std::move(faces) | kdl::fold | kdl::and_then([&](auto brushFaces) {
             return Brush::create(m_worldBounds, std::move(brushFaces));
           });
  }

  /** The solid hanging down from roofZ to the given underside, counter clockwise from above. */
  Result<Brush> buildInvertedBrush(
    const std::vector<vm::vec3d>& underside, const double roofZ, const bool steep) const
  {
    const auto up = [&](const vm::vec3d& point) {
      return vm::vec3d{point.x(), point.y(), roofZ};
    };

    auto faces = std::vector<Result<BrushFace>>{};
    faces.reserve(underside.size() + 2);
    faces.push_back(buildFace(
      underside[0],
      underside[1],
      underside[2],
      steep ? m_materials.cliff : m_materials.ground,
      !steep));
    faces.push_back(buildFace(
      up(underside[0]), up(underside[2]), up(underside[1]), m_materials.cliff, true));
    for (size_t i = 0; i < underside.size(); ++i)
    {
      const auto& a = underside[i];
      const auto& b = underside[(i + 1) % underside.size()];
      faces.push_back(buildFace(a, up(a), b, m_materials.cliff, false));
    }
    return std::move(faces) | kdl::fold | kdl::and_then([&](auto brushFaces) {
             return Brush::create(m_worldBounds, std::move(brushFaces));
           });
  }

  /** Projects the material from above, or along the axis that the face looks along most. */
  Result<BrushFace> buildFace(
    const vm::vec3d& p0,
    const vm::vec3d& p1,
    const vm::vec3d& p2,
    const std::string& material,
    const bool fromAbove) const
  {
    const auto axis =
      fromAbove ? vm::axis::z : vm::find_abs_max_component(vm::cross(p2 - p0, p1 - p0));
    const auto uAxis = axis == vm::axis::x ? vm::vec3d{0, 1, 0} : vm::vec3d{1, 0, 0};
    const auto vAxis = axis == vm::axis::z ? vm::vec3d{0, -1, 0} : vm::vec3d{0, 0, -1};
    return BrushFace::createFromValve(
      p0, p1, p2, material, m_uvAttributes, m_surfaceAttributes, uAxis, vAxis, m_format);
  }
};

} // namespace

TerrainBuildParams terrainBuildParamsForMap(const Map& map)
{
  return TerrainBuildParams{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};
}

Result<std::vector<Brush>> buildTerrainBrushes(
  const TerrainBuildParams& params,
  const TerrainGeneration& generation,
  const TerrainMaterials& materials,
  kdl::task_manager& taskManager,
  const std::atomic<bool>* cancelFlag,
  const std::function<void(int)>& onProgress)
{
  const auto totalRows = std::max<int32_t>(0, generation.rows);
  if (totalRows == 0)
  {
    return std::vector<Brush>{};
  }
  if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
  {
    return Error{"Cancelled"};
  }

  const size_t layers =
    (!generation.cells.empty() ? 1u : 0u) + (!generation.ceilingCells.empty() ? 1u : 0u);
  const auto builder = TerrainBrushBuilder{params, generation, materials};
  const size_t chunkCount = std::min<size_t>(size_t(totalRows), 64u);
  const size_t rowsPerChunk = (size_t(totalRows) + chunkCount - 1u) / chunkCount;

  auto completedRows = std::atomic<size_t>{0u};
  auto lastReportedPercent = std::atomic<int>{-1};
  auto progressMutex = std::mutex{};

  auto tasks = std::views::iota(size_t(0), chunkCount)
               | std::views::transform([&](const size_t chunkIdx) {
                   const auto startRow = int32_t(chunkIdx * rowsPerChunk);
                   const auto endRow =
                     std::min<int32_t>(totalRows, int32_t((chunkIdx + 1u) * rowsPerChunk));
                   return std::function{[&, startRow, endRow]() -> Result<std::vector<Brush>> {
                     auto chunkBrushes = std::vector<Brush>{};
                     chunkBrushes.reserve(
                       size_t(endRow - startRow)
                       * size_t(std::max<int32_t>(1, generation.columns)) * layers);
                     for (int32_t row = startRow; row < endRow; ++row)
                     {
                       if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
                       {
                         return Error{"Cancelled"};
                       }
                       auto rowRes = builder.buildRow(row);
                       if (!rowRes)
                       {
                         return std::get<Error>(rowRes.error());
                       }
                       auto rowBrushes = std::move(rowRes).value();
                       chunkBrushes.insert(
                         chunkBrushes.end(),
                         std::make_move_iterator(rowBrushes.begin()),
                         std::make_move_iterator(rowBrushes.end()));

                       const auto done =
                         completedRows.fetch_add(1u, std::memory_order_relaxed) + 1u;
                       if (onProgress)
                       {
                         const int pct =
                           int((done * 100u) / size_t(totalRows));
                         auto prev = lastReportedPercent.load(std::memory_order_relaxed);
                         if (
                           pct > prev
                           && lastReportedPercent.compare_exchange_strong(prev, pct))
                         {
                           auto lock = std::unique_lock{progressMutex};
                           onProgress(pct);
                         }
                       }
                     }
                     return chunkBrushes;
                   }};
                 });

  return taskManager.run_tasks_and_wait(tasks) | kdl::fold
         | kdl::transform([&](auto chunks) {
             auto brushes = std::vector<Brush>{};
             brushes.reserve(generation.brushCount);
             for (auto& chunk : chunks)
             {
               brushes.insert(
                 brushes.end(),
                 std::make_move_iterator(chunk.begin()),
                 std::make_move_iterator(chunk.end()));
             }
             return brushes;
           });
}

Result<void> insertTerrainBrushes(Map& map, std::vector<Brush> brushes)
{
  auto nodes = std::vector<Node*>{};
  nodes.reserve(brushes.size());
  for (auto& brush : brushes)
  {
    nodes.push_back(new BrushNode{std::move(brush)});
  }

  auto transaction = Transaction{map, "Create Terrain"};
  deselectAll(map);
  const auto added = addNodes(map, {{&parentForNodes(map), nodes}});
  if (added.empty())
  {
    transaction.cancel();
    return Error{"The brushes could not be added to the map"};
  }
  selectNodes(map, added);
  if (!transaction.commit())
  {
    return Error{"The brushes could not be added to the map"};
  }
  return kdl::void_success;
}

Result<void> createTerrainBrushes(
  Map& map, const TerrainGeneration& generation, const TerrainMaterials& materials)
{
  return buildTerrainBrushes(
           terrainBuildParamsForMap(map), generation, materials, map.taskManager())
         | kdl::and_then([&](auto brushes) {
             return insertTerrainBrushes(map, std::move(brushes));
           });
}

} // namespace tb::mdl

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
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/TerrainGenerator.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"

#include "kd/result_fold.h"
#include "kd/task_manager.h"

#include "vm/vec.h"

#include <functional>
#include <iterator>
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
    const Map& map, const TerrainGeneration& generation, const TerrainMaterials& materials)
    : m_generation{generation}
    , m_materials{materials}
    , m_format{map.worldNode().mapFormat()}
    , m_worldBounds{map.worldBounds()}
    , m_uvAttributes{map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes}
    , m_surfaceAttributes{
        map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes}
  {
  }

  Result<std::vector<Brush>> buildRow(const int32_t row) const
  {
    auto brushes = std::vector<Result<Brush>>{};
    for (int32_t column = 0; column < m_generation.columns; ++column)
    {
      const auto& cell =
        m_generation.cells[size_t(row) * size_t(m_generation.columns) + size_t(column)];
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
      if (cell.flat())
      {
        // the first triangle with the second one's own corner put in between
        auto points = triangle(0);
        const auto others = triangle(1);
        points.insert(
          cell.diagonal == 0 ? points.end() : std::next(points.begin(), 2),
          cell.diagonal == 0 ? others[2] : others[1]);
        brushes.push_back(buildBrush(points, cell.steep[0]));
      }
      else
      {
        brushes.push_back(buildBrush(triangle(0), cell.steep[0]));
        brushes.push_back(buildBrush(triangle(1), cell.steep[1]));
      }
    }
    return std::move(brushes) | kdl::fold;
  }

private:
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

Result<void> createTerrainBrushes(
  Map& map, const TerrainGeneration& generation, const TerrainMaterials& materials)
{
  const auto builder = TerrainBrushBuilder{map, generation, materials};
  auto tasks = std::views::iota(0, generation.rows) | std::views::transform([&](const auto row) {
                 return std::function{[&builder, row]() { return builder.buildRow(row); }};
               });

  return map.taskManager().run_tasks_and_wait(tasks) | kdl::fold
         | kdl::and_then([&](auto rows) -> Result<void> {
             auto nodes = std::vector<Node*>{};
             nodes.reserve(generation.brushCount);
             for (auto& row : rows)
             {
               for (auto& brush : row)
               {
                 nodes.push_back(new BrushNode{std::move(brush)});
               }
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
           });
}

} // namespace tb::mdl

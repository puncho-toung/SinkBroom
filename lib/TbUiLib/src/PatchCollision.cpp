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

#include "ui/PatchCollision.h"

#include "mdl/Map_Patches.h"

#ifdef TB_ENABLE_LIT_PREVIEW
#include "lit/EngineGeometry.h"
#include "ui/LitSnapshotBuilder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#endif

namespace tb::ui
{

#ifdef TB_ENABLE_LIT_PREVIEW
namespace
{

/**
 * The patch as the lit preview hands it to the engine code: LitSnapshotBuilder::addPatch
 * (each control point value through serialisedFloat, as the engine reads the saved map
 * back) feeding ChunkBuilder's addPatch (the engine's width is the row count, the point
 * of row r and column c at [c * rows + r], st through SetTexCoord), with the zero parse
 * origin of worldspawn, so the positions stay in world space.
 */
lit::EnginePatch toEnginePatch(const mdl::BezierPatch& patch)
{
  const auto rows = patch.pointRowCount();
  const auto columns = patch.pointColumnCount();
  const auto& controlPoints = patch.controlPoints();
  const auto& subdivisions = patch.explicitSubdivisions();

  auto engine = lit::EnginePatch{};
  engine.width = int(rows);
  engine.height = int(columns);
  engine.explicitSubdivisions = subdivisions.has_value();
  engine.horizontalSubdivisions = subdivisions ? int(subdivisions->horizontal) : 0;
  engine.verticalSubdivisions = subdivisions ? int(subdivisions->vertical) : 0;
  engine.controlPoints.resize(controlPoints.size());
  for (auto row = std::size_t{0}; row < rows; ++row)
  {
    for (auto column = std::size_t{0}; column < columns; ++column)
    {
      const auto& point = controlPoints[row * columns + column];
      // the snapshot keeps double(serialisedFloat(value)), ChunkBuilder takes float() of it
      auto value = std::array<float, 5>{};
      for (auto k = std::size_t{0}; k < 5; ++k)
      {
        value[k] = float(double(serialisedFloat(point[k])));
      }
      auto vert = lit::engineClearedVert();
      vert.xyz = {value[0], value[1], value[2]};
      lit::engineSetTexCoord(vert, value[3], value[4]);
      engine.controlPoints[column * rows + row] = vert;
    }
  }
  return engine;
}

vm::vec3f toVec(const lit::EngineVec3& point)
{
  return vm::vec3f{point[0], point[1], point[2]};
}

} // namespace
#endif

bool patchCollisionAvailable()
{
#ifdef TB_ENABLE_LIT_PREVIEW
  return true;
#else
  return false;
#endif
}

std::vector<vm::vec3f> patchCollisionEdges(const mdl::BezierPatch& patch)
{
#ifdef TB_ENABLE_LIT_PREVIEW
  const auto polygons = lit::enginePatchCollisionPolygons(toEnginePatch(patch));
  if (!polygons)
  {
    return {};
  }

  // each edge once: an edge shared by two polygons has the same two grid vertex numbers.
  // Every cell edge joins a vertex to the one 1, width or width + 1 after it, so one bit
  // per kind at the lower vertex tells the edges already emitted. Zero-length edges (a
  // pinched cell's coinciding corners) draw nothing and are left out.
  const auto width = polygons->width;
  const auto edgeBit = [&](const int difference) -> std::uint8_t {
    return difference == 1 ? 1 : difference == width ? 2 : 4;
  };
  auto emitted = std::vector<std::uint8_t>(
    std::size_t(polygons->width) * std::size_t(polygons->height), 0);
  auto edges = std::vector<vm::vec3f>{};
  edges.reserve(polygons->points.size() * 2);

  auto first = std::size_t{0};
  for (const auto size : polygons->polygonSizes)
  {
    for (auto i = std::size_t{0}; i < size; ++i)
    {
      const auto a = first + i;
      const auto b = first + (i + 1) % size;
      const auto [low, high] =
        std::minmax(polygons->vertexNumbers[a], polygons->vertexNumbers[b]);
      const auto bit = edgeBit(high - low);
      auto& mask = emitted[std::size_t(low)];
      if ((mask & bit) == 0 && polygons->points[a] != polygons->points[b])
      {
        edges.push_back(toVec(polygons->points[a]));
        edges.push_back(toVec(polygons->points[b]));
      }
      mask |= bit;
    }
    first += size;
  }
  return edges;
#else
  static_cast<void>(patch);
  return {};
#endif
}

mdl::PatchSubdivisions automaticPatchSubdivisions(const mdl::BezierPatch& patch)
{
#ifdef TB_ENABLE_LIT_PREVIEW
  if (const auto steps = lit::enginePatchAutomaticSubdivisions(toEnginePatch(patch)))
  {
    return mdl::PatchSubdivisions{std::size_t(steps->first), std::size_t(steps->second)};
  }
#endif
  // the model's own base: 1 along a straight direction, else the default
  return mdl::defaultAutomaticPatchSubdivisions(patch);
}

std::optional<mdl::PatchGridParams> gamePatchGridParams(const mdl::BezierPatch& patch)
{
#ifdef TB_ENABLE_LIT_PREVIEW
  if (auto params = lit::enginePatchAutomaticParameters(toEnginePatch(patch)))
  {
    // the engine's width is the editor's rows direction (MapFile.cpp:330-352)
    return mdl::PatchGridParams{
      std::move(params->widthParams), std::move(params->heightParams)};
  }
#else
  static_cast<void>(patch);
#endif
  return std::nullopt;
}

void installGamePatchGridProvider()
{
#ifdef TB_ENABLE_LIT_PREVIEW
  mdl::setAutomaticPatchGridProvider(gamePatchGridParams);
#endif
}

void uninstallGamePatchGridProvider()
{
#ifdef TB_ENABLE_LIT_PREVIEW
  mdl::setAutomaticPatchGridProvider({});
#endif
}

} // namespace tb::ui

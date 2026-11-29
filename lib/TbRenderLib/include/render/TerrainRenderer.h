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

#include "base/Color.h"
#include "mdl/TerrainNode.h"
#include "render/EdgeRenderer.h"
#include "render/TriangleRenderer.h"

#include <array>
#include <functional>
#include <unordered_map>

namespace tb
{
namespace mdl
{
class EditorContext;
} // namespace mdl

namespace render
{
class RenderBatch;
class RenderContext;

/**
 * The terrain preview (Phase 2C, stage 2C-3, outcome M of section 5): one vertex buffer per
 * tile holding M3.3's exact exposed mesh, built lazily for tiles in view and rebuilt when the
 * tile or one of its eight neighbours changes (their immutable Terrain pointers are compared),
 * culled per tile against the camera's frustum. 3D views draw the shaded mesh, 2D views its
 * edges. No CPU copy is kept: the vertex arrays release theirs on upload.
 */
class TerrainRenderer
{
private:
  using Source = std::array<const mdl::Terrain*, 9>; // the tile, then its neighbours

  struct Tile
  {
    bool valid = false;
    Source builtFrom{};
    TriangleRenderer mesh;
    DirectEdgeRenderer edges;
  };

  const mdl::EditorContext& m_editorContext;
  std::function<mdl::TerrainNeighbours(const mdl::Terrain&)> m_neighbours;
  std::unordered_map<const mdl::TerrainNode*, Tile> m_tiles;
  bool m_tint = false;
  Color m_tintColor;
  Color m_edgeColor;

public:
  explicit TerrainRenderer(const mdl::EditorContext& editorContext);

  void addTile(mdl::TerrainNode& terrainNode);
  void removeTile(mdl::TerrainNode& terrainNode);
  void invalidateTile(mdl::TerrainNode& terrainNode);
  void invalidate();
  void clear();

  /** How a tile's neighbours are found; without it every tile border counts as open. */
  void setNeighbours(std::function<mdl::TerrainNeighbours(const mdl::Terrain&)> neighbours);

  void setTint(bool tint);
  void setTintColor(const Color& tintColor);
  void setEdgeColor(const Color& edgeColor);

  void render(RenderContext& renderContext, RenderBatch& renderBatch);

  /** The number of tiles this renderer holds. */
  size_t tileCount() const;

private:
  Source source(const mdl::TerrainNode& terrainNode, mdl::TerrainNeighbours& neighbours) const;
  void validate(
    const mdl::TerrainNode& terrainNode,
    const mdl::TerrainNeighbours& neighbours,
    const Source& source,
    Tile& tile) const;
};

} // namespace render
} // namespace tb

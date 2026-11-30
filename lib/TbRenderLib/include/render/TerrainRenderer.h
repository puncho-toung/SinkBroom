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
#include "gl/IndexArray.h"
#include "gl/VertexArray.h"
#include "mdl/TerrainNode.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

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
 * The terrain preview's meshes (Phase 2C, stage 2C-3, outcome M of section 5; review F6): one
 * vertex buffer a tile holding M3.3's exact exposed mesh, shared by the map's default, selection
 * and locked renderers, so a tile that changes renderer (a selection, lock or visibility change)
 * keeps its buffer. A mesh is rebuilt only when its own terrain changes (Terrain::revision) or
 * when what it reads from a neighbour does (Terrain::previewBorderKey): a dab re-meshes the
 * changed tiles and only those neighbours whose shared border it changed. No CPU copy is kept:
 * the vertex arrays release theirs on upload, and 2D views draw the edges from the same buffer
 * through one shared line index array.
 */
class TerrainMeshes
{
public:
  struct Stats
  {
    uint64_t built = 0;    // meshes built
    uint64_t kept = 0;     // meshes a neighbour's change left as they were
    uint64_t verified = 0; // tiles whose keys were compared after a terrain change
  };

private:
  struct Key
  {
    uint64_t revision = 0; // 0: not built
    std::array<uint64_t, 8> neighbourRevisions{};
    std::array<uint64_t, 8> borders{};
  };

  struct Mesh
  {
    Key key;
    uint64_t epoch = 0; // the change epoch at which the key was last compared
    gl::VertexArray vertices;
    size_t triangles = 0;
  };

  std::function<mdl::TerrainNeighbours(const mdl::Terrain&)> m_neighbours;
  std::unordered_map<const mdl::TerrainNode*, Mesh> m_meshes;
  uint64_t m_epoch = 1;
  gl::IndexArray m_edgeIndices;
  size_t m_edgeIndexTriangles = 0;
  Stats m_stats;

public:
  TerrainMeshes();
  ~TerrainMeshes();

  /** How a tile's neighbours are found; without it every tile border counts as open. */
  void setNeighbours(std::function<mdl::TerrainNeighbours(const mdl::Terrain&)> neighbours);

  /** A tile was added, removed or changed somewhere: the next update compares the keys again. */
  void invalidate();
  /** The tile left the document: its buffer is released. */
  void remove(const mdl::TerrainNode& terrainNode);
  void clear();

  /**
   * Brings the given tiles' meshes up to date, building the dirty ones on worker threads (CPU
   * work on immutable terrains; GL is touched only when the batch prepares the arrays).
   */
  void update(const std::vector<const mdl::TerrainNode*>& tiles);

  /** The tile's mesh after update(), or null. */
  const gl::VertexArray* vertices(const mdl::TerrainNode& terrainNode) const;
  size_t triangles(const mdl::TerrainNode& terrainNode) const;

  /** Line indices over the edges of at least the given number of triangles (0 1 1 2 2 0 3 4 ...). */
  gl::IndexArray edgeIndices(size_t triangles);

  const Stats& stats() const;
  size_t size() const;
};

/**
 * The tiles one of the map's object renderers draws (default, selection or locked): culled per
 * tile against the camera's frustum (and, in 3D, its far plane), drawn from the shared meshes
 * with one shader set-up for all tiles: 3D views the shaded mesh with the renderer's tint, 2D
 * views its edges. Moving a tile in or out is a set operation; invalidate() marks nothing, as
 * the meshes depend only on the terrains (not on materials, preferences or the editor context).
 */
class TerrainRenderer
{
private:
  const mdl::EditorContext& m_editorContext;
  std::shared_ptr<TerrainMeshes> m_meshes;
  std::unordered_set<const mdl::TerrainNode*> m_tiles;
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

  /** The meshes this renderer draws from (shared by the map's three object renderers). */
  void setMeshes(std::shared_ptr<TerrainMeshes> meshes);

  void setTint(bool tint);
  void setTintColor(const Color& tintColor);
  void setEdgeColor(const Color& edgeColor);

  void render(RenderContext& renderContext, RenderBatch& renderBatch);

  /** The number of tiles this renderer holds. */
  size_t tileCount() const;
};

} // namespace render
} // namespace tb

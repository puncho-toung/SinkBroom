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
#include "mdl/EntityNode.h"
#include "mdl/HitType.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace tb::mdl
{
class Terrain;
class TerrainNode;

/** The target of a terrain hit: the tile, the span and the face role (TC7: 0 top, 1 bottom, 2-4 sides). */
struct TerrainHit
{
  TerrainNode* node = nullptr;
  uint32_t spanId = 0;
  uint8_t role = 0;
};

/** One preview triangle in the map frame, counter-clockwise seen from outside, a normal per vertex. */
struct TerrainPreviewTriangle
{
  vm::vec3f p[3];
  vm::vec3f n[3];
  uint32_t spanId = 0;
  uint16_t material = 0;
  uint8_t role = 0;
};

/** The terrains of the eight tiles around a tile (null where there is none), W E S N SW SE NW NE. */
using TerrainNeighbours = std::array<const Terrain*, 8>;

/**
 * A func_terrain tile (Phase 2C, stage 2C-3, SC3.1). It is an EntityNode, so layers,
 * selection, visibility, copy and paste and write order treat it as an entity; its Entity
 * carries the decoded rows (Entity::terrain) and only the keys the row codec does not own.
 * It has no children, is never removed for being empty, lives in a layer only (never in a
 * group), and moves only by whole tiles in X and Y. It caches nothing but its bounds: the
 * preview mesh lives in the renderer's vertex buffers and picking reads the arrays.
 */
class TerrainNode : public EntityNode
{
public:
  static const HitType::Type TerrainHitType;

private:
  mutable std::optional<vm::bbox3d> m_cachedBounds;

public:
  /** The entity must carry a terrain (Entity::terrain). */
  explicit TerrainNode(Entity entity);

  const Terrain& terrain() const;

private: // implement Node interface
  const vm::bbox3d& doGetLogicalBounds() const override;
  const vm::bbox3d& doGetPhysicalBounds() const override;

  Node* doClone(const vm::bbox3d& worldBounds) const override;

  bool doCanAddChild(const Node& child) const override;
  bool doRemoveIfEmpty() const override;

  void doPick(
    const EditorContext& editorContext,
    const vm::ray3d& ray,
    PickResult& pickResult) override;

private: // implement EntityNodeBase interface
  void doPropertiesDidChange(const vm::bbox3d& oldBounds) override;

  deleteCopyAndMove(TerrainNode);
};

/** The terrain node of a node, or null. */
const TerrainNode* asTerrainNode(const Node* node);
TerrainNode* asTerrainNode(Node* node);

/**
 * Calls f(a, b, c, spanId, material, role) for both caps of every span and both triangles of
 * every side taller than zero at an endpoint, in the map frame, counter-clockwise seen from
 * outside; degenerate triangles are skipped. Picking and the fallback preview use it.
 */
void forEachTerrainFace(
  const Terrain& terrain,
  const std::function<void(
    const vm::vec3f&, const vm::vec3f&, const vm::vec3f&, uint32_t, uint16_t, uint8_t)>& f);

/**
 * The exact exposed mesh of a tile (M3.3 BuildPreview over the tile and its neighbours): buried
 * faces left out, cap normals smoothed across connected fans, side pieces from the edge sweep.
 * Falls back to buildSimpleTerrainPreview when the core refuses the set.
 */
std::vector<TerrainPreviewTriangle> buildTerrainPreview(
  const Terrain& terrain, const TerrainNeighbours& neighbours);

/** Every face of forEachTerrainFace with a flat normal: the fallback preview. */
std::vector<TerrainPreviewTriangle> buildSimpleTerrainPreview(const Terrain& terrain);

/** How many times buildTerrainPreview has run in this process (the renderer's re-mesh count). */
uint64_t terrainPreviewBuilds();

} // namespace tb::mdl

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

#include "base/Result.h"

#include "vm/bbox.h"

#include <exact/ExactTerrain.h>

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace tb::mdl
{
class EntityProperty;

/**
 * One func_terrain tile (Phase 2C, stage 2C-3, contracts TC3 and TC5): the decoded TC3 record
 * arrays and the tile header, immutable once built. An Entity holds it through a shared const
 * pointer, so the entity copies kept by the undo stack share the arrays; an edit builds a new
 * Terrain and swaps the whole entity (one complete snapshot per swap, so collated swaps lose
 * nothing).
 */
class Terrain
{
public:
  static constexpr const char* Classname = "func_terrain";
  static constexpr const char* FitKey = "terrain_fit";
  static constexpr const char* NameKey = "name";

private:
  int32_t m_origin[3] = {0, 0, 0};
  uint32_t m_tileId = 0;
  uint16_t m_step = 0;
  std::vector<exact::terrain::Column> m_columns;
  std::vector<exact::terrain::Span> m_spans;
  std::vector<exact::terrain::Sample> m_samples;
  std::vector<std::string> m_materials;
  std::vector<const char*> m_materialPointers;
  std::string m_name;
  exact::terrain::Tile m_tile{};
  uint32_t m_maxGeneration = 0;
  uint32_t m_spanHighWater = 0;
  uint32_t m_sampleHighWater = 0;
  vm::bbox3d m_bounds;
  uint64_t m_revision = 0;
  mutable std::once_flag m_previewKeysOnce;
  mutable std::array<uint64_t, 8> m_previewKeys{};

public:
  Terrain(
    uint32_t tileId,
    const int32_t origin[3],
    uint16_t step,
    std::vector<exact::terrain::Column> columns,
    std::vector<exact::terrain::Span> spans,
    std::vector<exact::terrain::Sample> samples,
    std::vector<std::string> materials,
    uint32_t spanHighWater = 0,
    uint32_t sampleHighWater = 0);

  Terrain(const Terrain&) = delete;
  Terrain& operator=(const Terrain&) = delete;

  /**
   * Decodes the TC5 rows among the given entity properties (DecodeRows). Returns null on a
   * refusal and, when error is given, the TC4 word of the first problem ("decode", "version",
   * "canonical", "range", ...).
   */
  static std::shared_ptr<const Terrain> decode(
    const std::vector<EntityProperty>& properties, std::string* error = nullptr);

  /** True for the keys the row codec owns (TC5 keys 3-7, 9-12); terrain_fit is not one. */
  static bool isRowKey(std::string_view key);

  /** The row name of a tile, terrain_x<TX>_y<TY> (TC5 key 2). */
  static std::string rowName(uint32_t tileId);

  static uint32_t makeTileId(int16_t tx, int16_t ty);

  /** The tile view the exact core reads; it points into this object. */
  const exact::terrain::Tile& tile() const;

  uint32_t tileId() const;
  int16_t tx() const;
  int16_t ty() const;
  const int32_t* origin() const;
  uint16_t step() const;
  const std::string& name() const;

  const std::vector<exact::terrain::Column>& columns() const;
  const std::vector<exact::terrain::Span>& spans() const;
  const std::vector<exact::terrain::Sample>& samples() const;
  const std::vector<std::string>& materials() const;

  /** The largest generation (strokeId) of any record, 0 when none (TC3). */
  uint32_t maxGeneration() const;

  /** The id high-water marks: ids never reused within the tile in a session (SC3.1). */
  uint32_t spanHighWater() const;
  uint32_t sampleHighWater() const;

  /** TileBounds in the map frame (a superset of the fold's bounds). */
  const vm::bbox3d& bounds() const;

  /**
   * A number unique to this terrain value in the process, from a counter at construction and
   * never reused (unlike the object's address): the preview's key for the tile's own mesh.
   */
  uint64_t revision() const;

  /**
   * What the exact preview of a neighbour reads from this tile (review F6), for the neighbour on
   * the given side of it (TerrainNeighbours order: W E S N SW SE NW NE): a 64-bit key over the
   * step, the records of the columns along that border or at that corner, the samples at their
   * lattice vertices, and whether the preview core accepts this tile. 0 when the core cannot
   * read the tile (the neighbour's border counts as open, as with no tile), 1 when it reads but
   * refuses it (the neighbour falls back to the simple mesh). A neighbour whose key is unchanged
   * keeps its mesh. Computed once, on first use, from any thread.
   */
  uint64_t previewBorderKey(size_t side) const;

  /**
   * The TC5 entity block keys in order (EncodeRowsEx): classname, name, the rows and, when fit
   * is 0..64, terrain_fit in its place. Fails only on a tile the codec refuses.
   */
  Result<std::vector<EntityProperty>> encodeRows(int32_t fit) const;

  /** RowsCrc over the rows encodeRows writes (TC5's geometry CRC). */
  uint32_t rowsCrc() const;

  /**
   * The same tile moved by whole tiles in X and Y and by dz units in Z; fails outside TC1's
   * bounds. Records are unchanged (a move stamps nothing).
   */
  Result<std::shared_ptr<const Terrain>> translated(int32_t dtx, int32_t dty, int32_t dz) const;

  /** Whole-content equality (header, records, materials). */
  bool sameContent(const Terrain& other) const;

private:
  void rebuildView();
  void computePreviewKeys() const;
};

/** The integer terrain_fit of an entity property value, or -1 when absent or not 0..64. */
int32_t parseTerrainFit(const std::string* value);

} // namespace tb::mdl

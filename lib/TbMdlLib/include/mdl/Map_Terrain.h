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
#include "mdl/Entity.h"
#include "mdl/NodeContents.h"
#include "mdl/TerrainNode.h"

#include "TerrainPath.h"

#include "kd/flat_map.h"

#include "vm/mat.h"
#include "vm/vec.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace terrainedit
{
class LiveBudget;
}

namespace tb::mdl
{
class Grid;
class Hit;
class Map;
class Node;
class PickResult;
class Terrain;
class TerrainNode;
class WorldNode;

/**
 * The entity of a terrain node after the given transformation. Only a translation by whole
 * tiles in X and Y (multiples of 1024) and whole units in Z inside TC1's bounds is accepted
 * (SC3.1); anything else fails, which refuses the whole transformation of a selection.
 */
Result<Entity> transformTerrainEntity(
  const TerrainNode& terrainNode, const vm::mat4x4d& transformation);

/** The terrain tiles of the document by tileId (TC3). A duplicate keeps the first. */
std::unordered_map<uint32_t, TerrainNode*> collectTerrainTiles(WorldNode& worldNode);

/** The tileId of the tile (tx + dx, ty + dy), or nothing outside int16. */
std::optional<uint32_t> neighbourTileId(const Terrain& terrain, int dx, int dy);

/**
 * The document's tiles by tileId, rebuilt on first use after invalidate(). The renderer uses
 * it for the neighbours of the exact preview; invalidate it whenever a tile is added, removed
 * or moved.
 */
class TerrainTileIndex
{
private:
  std::unordered_map<uint32_t, TerrainNode*> m_tiles;
  bool m_valid = false;

public:
  void invalidate();
  const TerrainNode* find(WorldNode& worldNode, uint32_t tileId);
  TerrainNeighbours neighbours(WorldNode& worldNode, const Terrain& terrain);
};

/**
 * SC3.1 on add and paste: a tile goes into a layer only, never onto an existing tile or a tile
 * added with it, and only with an entity terrainEntityRefusal accepts. Logs and returns false
 * otherwise; addNodes then deletes the nodes, as it owns them (review F4).
 */
bool checkTerrainAdd(Map& map, const kdl::flat_map<Node*, std::vector<Node*>>& nodes);

/**
 * Duplicate-like adds with tiles among the nodes (paste, review F4): removes from nodes, and
 * deletes, every tile that checkTerrainAdd would refuse (a parent that is not a layer, a
 * (TX, TY) the document or an earlier tile of the same add holds, an entity
 * terrainEntityRefusal refuses), so that the rest can be added, and logs one warning that
 * starts with the operation's name. Returns the number of tiles left out.
 */
size_t dropTerrainTilesThatCannotBeAdded(
  Map& map, kdl::flat_map<Node*, std::vector<Node*>>& nodes, const std::string& operation);

/**
 * Whether the selection holds a terrain tile at any depth: such a selection moves by whole tiles
 * in X and Y.
 */
bool selectionHasTerrainTiles(const Map& map);

/**
 * After a duplicate that is to be moved (Ctrl+arrow, a Ctrl-drag; Fable w2 F2): a tile is never
 * duplicated, so a tile still selected is an original the move must not take. Returns false,
 * with one warning, when the selection holds one.
 */
bool terrainDuplicateMayMove(Map& map);

/**
 * The move of a selection that holds a terrain tile, made one a tile can take (review F9): X and
 * Y rounded to whole tiles (1024 units; the grid tops at 256), Z to the grid and then to whole
 * units (the grid goes below one unit; review Q5-F2). The move tool snaps
 * its drags with it, and a nudge steps a whole tile in X and Y.
 */
vm::vec3d snapTerrainMove(const Grid& grid, const vm::vec3d& delta);

/**
 * Checks that transforming the given nodes keeps one tile per (TX, TY) in the document and
 * moves tiles only as transformTerrainEntity allows; logs (once while it repeats, see
 * Map::logTerrainRefusal) and returns false otherwise.
 */
bool checkTerrainTransform(
  Map& map, const std::vector<Node*>& nodesToTransform, const vm::mat4x4d& transformation);

/**
 * Why a property cannot stand on the given entity, or nothing (SC3.1, review F2); value is null
 * for a key being removed. Only a terrain tile refuses anything. Its node keeps the keys the row
 * codec does not own, and NodeWriter writes them after the rows, so the codec must class each of
 * them as one it knows: classname (func_terrain) and name (the row name) are fixed, and so are
 * the row keys; terrain_fit takes 0..64; terrain_shade_<N|E|S|W>[_<k>] (2C-4) is free; any other
 * key that starts with terrain_, compared without case, is refused (RowClass -1: the saved tile
 * would not decode), and so is a case variant of classname or name, which the engine's
 * case-insensitive dictionary would merge into the tile's own key.
 */
std::optional<std::string> terrainPropertyRefusal(
  const Entity& entity, const std::string& key, const std::string* value);

/**
 * Why the entity of a terrain node cannot be written as rows the codec decodes, or nothing: it
 * carries a terrain, classname func_terrain, name the tile's row name, and every property
 * passes terrainPropertyRefusal.
 */
std::optional<std::string> terrainEntityRefusal(const Entity& entity);

/**
 * terrainEntityRefusal for every terrain node among the swaps (review F2). Every way a property
 * is set (the entity inspector's set, add, rename and remove, the smart editors, default
 * properties, issue quick fixes) ends in updateNodeContents, which calls this first. Logs the
 * first refusal as an error and returns false.
 */
bool checkTerrainContents(
  Map& map, const std::vector<std::pair<Node*, NodeContents>>& nodesToSwap);

/**
 * The hit a sculpt dab starts from (review F5): the nearest hit on any node (a brush, entity,
 * patch or tile) when that is a tile the user can edit, else no hit. A brush in front of the
 * ground blocks the dab, and so does a locked tile; hidden nodes are never picked.
 */
const Hit& terrainSculptHit(const PickResult& pickResult);

/**
 * M3.5'' inputs for one tile: F = the distinct floor top-cap keys (IsFloor at the AAS's
 * minFloorCos) in each 512 x 512 cell of the AAS split grid, summed over the cells, and T = the
 * cells holding terrain.
 */
struct TerrainAreaFeatures
{
  uint64_t floorKeys = 0;
  uint64_t cells = 0;
  uint64_t floorCaps = 0; // floor top caps, each counted (a fitted region counts once in F)
};

TerrainAreaFeatures terrainAreaFeatures(const Terrain& terrain);

/**
 * M3.5'': areas ~ alpha F + beta C + gamma T (C = floor caps), least squares on P5's eight x8k
 * maps (residuals printed by tools/fit_area_model.py, never gated). The plan's two-term form
 * left +-30 % residuals between raw and fitted maps; the third term is the plan's escape hatch.
 */
struct TerrainAreaModel
{
  const char* name;
  double alpha;
  double beta;
  double gamma;
};

/** aas48 alone, and the six AAS types summed (the memory budget's unit). */
extern const TerrainAreaModel TerrainAreaModels[2];

/**
 * The six-type area total at which the AAS reaches the memory budget: R5's 16 GB judged at 3/4
 * headroom leaves about 7.3 GB for the AAS, about 4.2 M areas at 1.7 KB an area
 * (plans/single-map/2C/README.md section 2.1). The compile-time budget (U3.2) is not ruled.
 */
inline constexpr double TerrainAreaBudgetSixTypes = 4.2e6;

/**
 * The document's terrain budget (WP3.9): M3.5''s live unique-plane count (a key multiset per
 * tile, exact by construction) and the M3.5'' features, brought up to date by sync(), which
 * replaces only the tiles whose immutable Terrain changed (an edit, an undo, a redo, a move).
 */
class TerrainDocumentBudget
{
private:
  struct Entry
  {
    std::shared_ptr<const Terrain> terrain;
    TerrainAreaFeatures features;
    bool refused = false; // the core refused the tile's keys (review Q-F4)
  };

  std::unique_ptr<terrainedit::LiveBudget> m_budget;
  std::unordered_map<uint32_t, Entry> m_tiles;
  TerrainAreaFeatures m_total;
  size_t m_refused = 0;

public:
  TerrainDocumentBudget();
  ~TerrainDocumentBudget();

  // the live count reads tile images through this object (review F6): it never moves
  TerrainDocumentBudget(const TerrainDocumentBudget&) = delete;
  TerrainDocumentBudget& operator=(const TerrainDocumentBudget&) = delete;

  void sync(WorldNode& worldNode);

  const terrainedit::LiveBudget& liveBudget() const;
  size_t tiles() const;
  size_t uniquePlanes() const;
  /** Tiles whose keys the core refused (malformed rows kept as nodes); not counted. */
  size_t refusedTiles() const;
  /** About how many bytes the live count holds (its table and this budget's entries). */
  size_t memoryBytes() const;
  const TerrainAreaFeatures& features() const;
  double modelledAreas(const TerrainAreaModel& model) const;
};

/** One line for the status bar: tiles, unique planes and modelled areas, or empty without terrain. */
std::string describeTerrain(Map& map);

/**
 * WP3.12, after a save: whole-map ValidateTile on the task manager (cross-tile rules included)
 * and a log line with tiles, unique planes, modelled areas and diagnostics. Never blocks or
 * changes the save; returns the number of diagnostics.
 */
size_t reportTerrainAfterSave(Map& map);

/** The kernels a dab runs (WP3.5/3.6; M3.2a, M3.4). */
enum class TerrainDabKind
{
  Raise,
  Lower,
  Smooth,
  Paint,
  Fit,
  Add,   // WP3.7 stamps: solid added over the stamp's interval at each lattice vertex
  Carve, // and carved out of it
};

/** One dab of a stroke, picked on a cap (a TerrainHit with role 0 or 1). */
struct TerrainDab
{
  TerrainDabKind kind = TerrainDabKind::Raise;
  uint32_t tileId = 0;
  uint32_t spanId = 0;
  uint8_t role = 0;          // 0 top cap, 1 bottom cap
  vm::vec2d center;          // map frame
  int32_t radius = 256;      // units, 1..65536
  uint8_t falloff = 0;       // terrainedit::Falloff: smooth, flat, linear
  int32_t amount = 8;        // raise/lower: units; smooth: strength in 1/65536; paint: blend delta; fit: tau
  std::string material;      // paint and add: the material token (paint: empty = blend only)
  uint8_t roleMask = 1;      // paint: bit k = material slot k (top, bottom, sides)
  double centerZ = 0;        // add/carve: the stamp's centre height (the picked point)
  int32_t height = 128;      // add/carve: the stamp's half height
  bool box = false;          // add/carve: a box instead of an ellipsoid
};

/** WP3.8: RB's flat and Voronoi noise; LF1/LF2: the landform presets (TerrainField.h). */
enum class TerrainGeneratorKind
{
  Flat,
  Noise,
  Plains,
  Hills,
  Dunes,
  Ridges,
  Mesa,
  Terraces,
};

/** LF1's finish (README 3.4 ruling 1): fine = quantum 8, medium 16, coarse facet 256 on 16. */
enum class TerrainGeneratorDetail
{
  Fine,
  Medium,
  Coarse,
};

/** WP3.8: the generator's settings (M3.2a GenParams over world tiles); LF1/LF2's too. */
struct TerrainGeneratorSettings
{
  int16_t tx0 = 0, ty0 = 0, tx1 = 0, ty1 = 0; // inclusive tile rectangle
  int32_t originZ = 0;
  uint16_t step = 128;
  TerrainGeneratorKind kind = TerrainGeneratorKind::Noise;
  int32_t base = 0;        // map-frame bottom of the generated solid
  int32_t height = 256;    // flat and noise: the map-frame top
  int32_t amplitude = 256; // the noise's amplitude
  double frequency = 0.5;  // cycles a 1024-unit tile (LF1: the wavelength is 1024 / it)
  double roughness = 0.5;
  int32_t seed = 1;
  std::string material = "common/caulk";
  // LF1/LF2, the landforms (terrainedit::FieldParams; a preset sets them)
  int32_t floor = 256;    // the map-frame top where the field is 0
  int32_t relief = 320;   // the top where it is 1, above floor
  int32_t size = 2048;    // the base wavelength; dunes: the crest spacing
  double sharpness = 0.0; // 0 rolling, 1 ridged crests
  double erosion = 0.0;   // octaves damped by the slope below
  double detail = 0.67;   // the weight of each finer octave
  int32_t wind = 37;      // dunes: whole degrees the wind blows toward (0 = +X, 90 = +Y)
  TerrainGeneratorDetail finish = TerrainGeneratorDetail::Medium;
  int32_t levels = 4; // terraces: shelves; mesa: tiers
  int32_t riser = 128;
  bool ramp = false;         // ramp risers instead of walls
  double breaks = 0.5;       // walls: the share opened into ramps
  double cover = 0.4;        // mesa: about the plateaus' share of the ground
  std::string cliffMaterial; // wall sides and steep caps; empty = material
};

/**
 * LF1/LF2: the kind, and a landform's preset sliders and finish (SetFieldPreset). Fix round 2:
 * settings.kind is the kind being left; the base takes the new kind's default (a landform
 * TerrainLandformBase, Flat and Noise 0) only while it still holds the old kind's, so a typed
 * base survives a preset change.
 */
void setTerrainGeneratorPreset(
  TerrainGeneratorSettings& settings, TerrainGeneratorKind kind);

/** LF1: the smallest size the kind takes at the settings' step (4 lattice steps, dunes 8). */
int32_t terrainGeneratorMinSize(const TerrainGeneratorSettings& settings);

/** LF1: the most tiles one generate builds (64 x 64, a 64k map). */
inline constexpr size_t TerrainGeneratorMaxTiles = 4096;

/**
 * Fix round 1 (F6): the base (the solid's bottom, map frame) a landform preset sets, deep
 * enough under the presets' tops for the path tool's default cuts; Flat and Noise keep theirs.
 */
inline constexpr int32_t TerrainLandformBase = -512;

/** What a generate would add, built off the document. */
struct TerrainGeneration
{
  std::vector<std::shared_ptr<const Terrain>> tiles; // row by row
  size_t skipped = 0;                                // positions a tile already holds
  std::string refusal; // why nothing can be added; empty when the tiles can be
  bool cancelled = false;
  size_t planes = 0;          // the readout: the unique planes of the tiles alone,
  int32_t zmin = 0, zmax = 0; // their tops' z range
  std::vector<uint32_t> islands; // and (LF2) its walk islands in floor caps, largest first
  // fix round 1 (F4): the lattice vertices on the edges the new tiles share with existing
  // terrain (fix round 2: a corner contact is none), those where the two tops differ by more
  // than a step (terrainedit::PATH_STEP_HEIGHT), the most
  size_t seamVertices = 0, seamSteps = 0;
  int32_t seamWorst = 0;
};

/** The document's tiles and their steps: what a generation reads of the document. */
std::unordered_map<uint32_t, uint16_t> terrainTileSteps(WorldNode& worldNode);

/**
 * Fix round 1 (F4): the document's terrain top at each lattice vertex on a tile border (the
 * highest sample of every tile holding it, map frame), keyed by terrainBorderKey: what a
 * generation's seam readout reads of the document.
 */
using TerrainBorderTops = std::unordered_map<uint64_t, int32_t>;
uint64_t terrainBorderKey(int64_t x, int64_t y);
TerrainBorderTops terrainBorderTops(WorldNode& worldNode);

/**
 * Builds a tile at every empty position of the rectangle, or the refusal: more than
 * TerrainGeneratorMaxTiles, a new tile that would share an edge with a tile of another
 * step (DIAG_STEP, README 3.2), or a tile the core refuses. Reads no document (any
 * thread); cancel, when given, is polled between tiles. With borders (F4), the readout's
 * seam counts compare the new tiles' tops with the existing terrain's on the vertices of the
 * edges they share.
 */
TerrainGeneration generateTerrain(
  const std::unordered_map<uint32_t, uint16_t>& existing,
  const TerrainGeneratorSettings& settings,
  const std::atomic<bool>* cancel = nullptr,
  const TerrainBorderTops* borders = nullptr);

/** Adds the generation's tiles in one transaction, or logs its refusal; returns how many. */
size_t addGeneratedTerrain(Map& map, TerrainGeneration generation);

/**
 * Adds a generated tile at every empty position of the rectangle (one transaction, existing
 * tiles untouched, records with generation 0 as TC3 has it for the generator). Returns the
 * number of tiles added; logs and adds nothing if any tile is refused.
 */
size_t generateTerrainTiles(Map& map, const TerrainGeneratorSettings& settings);

/** Where a commit's time went (ms), for the log and the cost gate (G3-7). */
struct TerrainCommitStats
{
  size_t tiles = 0;          // the fit's EditSet: touched tiles and their ring
  size_t dirtyClasses = 0;
  double gather = 0, unpack = 0, dirty = 0, fit = 0, gate = 0, pack = 0, command = 0,
         transaction = 0;
};

/** Where a dab's time went (ms; review F6): the editor's gather, unpack and copy, pack and
    command, and the core's kernel and stroke gate (ValidateSet of the set before and after). */
struct TerrainDabStats
{
  size_t tiles = 0;   // the dab's EditSet: the tiles under the dab and a one-tile ring
  size_t changed = 0; // the tiles the dab changed
  double gather = 0, unpack = 0, kernel = 0, gate = 0, pack = 0, command = 0;
};

struct TerrainStrokeResult
{
  uint8_t outcome = 2;       // terrainedit::Outcome: 0 exact, 1 approximated, 2 refused
  std::string message;       // a refusal's or approximation's first diagnostic word
  size_t tilesChanged = 0;
};

/**
 * LF3, the path tool: points clicked on the terrain (map frame, z = the surface where
 * each was clicked) and the path's settings (terrainedit::PathSettings). Nothing is added
 * to the map.
 */
struct TerrainPathDab
{
  std::vector<vm::vec3d> points;
  terrainedit::PathSettings settings;
  std::string material; // a ramp's fill: empty = the first point's tile's first material
};

/**
 * LF3: the readout of a path against the document's tiles (the AAS types that fit, the
 * worst grade, the thinnest roof), built as TerrainStroke::path builds its stamp; changes
 * nothing.
 */
terrainedit::PathReadout terrainPathReadout(Map& map, const TerrainPathDab& path);

/**
 * One terrain stroke (WP3.5, SC3.3-SC3.5, SC3.7): a long-running transaction holding one
 * TerrainStrokeCommand per dab, all with the stroke's id, so the stroke is one undo step.
 * Each dab runs its kernel on an EditSet of the tiles under the dab plus a one-tile ring,
 * passes the stroke gate (no Validate diagnostic the input did not have), stamps the changed
 * records with the strokeId and swaps only the changed tiles. Commit runs AutoFit on the
 * classes the stroke moved, at the start tile's terrain_fit, unless skipped; then commits.
 * Destroying an open stroke cancels it. A locked or hidden tile is never changed (review F5): in
 * a dab's or the fit's EditSet its samples are pinned, so the border it shares keeps its
 * heights, and a dab that would change it anyway is refused with "locked <name>" (the fit is
 * then skipped).
 */
class TerrainStroke
{
private:
  Map& m_map;
  uint32_t m_strokeId;
  bool m_open = true;
  std::unordered_map<uint32_t, TerrainNode*> m_tiles;
  std::unordered_map<uint32_t, std::shared_ptr<const Terrain>> m_before;
  uint32_t m_startTile = 0;
  bool m_started = false;
  TerrainCommitStats m_commitStats;
  TerrainDabStats m_dabStats;

public:
  TerrainStroke(Map& map, std::string name = "Sculpt Terrain");
  ~TerrainStroke();

  TerrainStroke(const TerrainStroke&) = delete;
  TerrainStroke& operator=(const TerrainStroke&) = delete;

  uint32_t strokeId() const;
  bool open() const;

  TerrainStrokeResult dab(const TerrainDab& dab);
  /**
   * LF3: a path's stamp (TerrainPath.h) as one more command of this stroke: its EditSet
   * is every tile the stamp's columns can touch plus a one-tile ring, locked and hidden
   * tiles pinned as in a dab; Carve, and for a ramp Add, then the dab's gate, stamp and
   * swap. Refused when the readout refuses the path, when a gathered tile has another
   * step, when a locked or hidden tile would change, or when a triangle would hold more
   * than three spans. Writes the readout when asked for one.
   */
  TerrainStrokeResult path(
    const TerrainPathDab& path, terrainedit::PathReadout* readout = nullptr);
  TerrainStrokeResult commit(bool fit = true);
  void cancel();

  const TerrainCommitStats& commitStats() const;
  /** The last dab's split, including a refused one's. */
  const TerrainDabStats& dabStats() const;
};

/** The entity of a TerrainNode for the given terrain: its properties, the new terrain and name. */
Entity makeTerrainEntity(Entity entity, std::shared_ptr<const Terrain> terrain);

} // namespace tb::mdl

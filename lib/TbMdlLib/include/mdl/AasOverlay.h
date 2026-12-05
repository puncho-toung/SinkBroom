/*
 Copyright (C) 2026 TrenchBroom contributors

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
#include "vm/mat.h"
#include "vm/plane.h"
#include "vm/vec.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tb::mdl
{

/**
 * The AAS bits an overlay carries: the values of the engine's neo/aas/AASFile.h.
 */
namespace AasBits
{
constexpr uint32_t AreaFloor = 1u << 0;
constexpr uint32_t AreaGap = 1u << 1;
constexpr uint32_t AreaLedge = 1u << 2;
constexpr uint32_t AreaLadder = 1u << 3;
constexpr uint32_t AreaLiquid = 1u << 4;
constexpr uint32_t AreaCrouch = 1u << 5;

constexpr uint32_t ContentsWater = 1u << 1;
constexpr uint32_t ContentsClusterPortal = 1u << 2;

constexpr uint32_t TravelWalk = 1u << 1;
constexpr uint32_t TravelCrouch = 1u << 2;
constexpr uint32_t TravelWalkOffLedge = 1u << 3;
constexpr uint32_t TravelBarrierJump = 1u << 4;
constexpr uint32_t TravelJump = 1u << 5;
constexpr uint32_t TravelLadder = 1u << 6;
constexpr uint32_t TravelSwim = 1u << 7;
constexpr uint32_t TravelWaterJump = 1u << 8;
constexpr uint32_t TravelTeleport = 1u << 9;
constexpr uint32_t TravelElevator = 1u << 10;
constexpr uint32_t TravelFly = 1u << 11;
constexpr uint32_t TravelSpecial = 1u << 12;
} // namespace AasBits

/**
 * Where an area's component lies against the main set (the components of the player
 * starts, else the largest), as the shared core classifies it.
 */
enum class AasComponentClass : int8_t
{
  None = -1, // not a graph node (no floor, no reach)
  Island = 0,
  EntryOnly = 1,
  Trap = 2,
  Main = 3,
};

struct AasOverlayArea
{
  uint16_t flags = 0;
  uint16_t contents = 0;
  AasComponentClass cls = AasComponentClass::None;    // under walk + air
  AasComponentClass clsAll = AasComponentClass::None; // under every non-fly reach
  uint16_t layer = 0;                                 // floors below this one
  int32_t cluster = 0;                                // < 0: a cluster portal
  uint32_t out = 0;
  uint32_t in = 0;
  int32_t comp = -1;    // component under the walking monsters' flags (walk + air)
  int32_t compAll = -1; // under every non-fly reach
  int32_t split = 0;    // the air split group, 0: none
  float floor = 0.0f;   // floor area, u^2 (XY)
  vm::vec3f center; // floor centroid; for other areas the mean of their reaches' starts
  float zmin = 0.0f;
  float zmax = 0.0f;
  uint32_t firstFloor = 0; // into AasOverlay::floors
  uint32_t floorCount = 0;
};

/** A floor or ladder polygon: count indices into AasOverlay::floorVertexIndices. */
struct AasOverlayFloor
{
  uint32_t area = 0;
  uint32_t first = 0;
  uint32_t count = 0;
};

/** A non-walk, non-fly reach (ledge drop, barrier jump, jump, ladder ...) with its ends.
 */
struct AasOverlayReach
{
  uint32_t from = 0;
  uint32_t to = 0;
  uint32_t type = 0;
  vm::vec3f start;
  vm::vec3f end;
};

struct AasOverlaySeed
{
  uint32_t kind = 0; // 0 a player start, 1 a monster of this type, 2 other
  std::string className;
  vm::vec3f origin;
  int32_t area = 0; // 0: no floor under it within the fall height
};

struct AasOverlayProblem
{
  std::string kind;
  int32_t level = 0; // 2 error, 1 warning, 0 info
  double score = 0.0;
  uint32_t area = 0;
  vm::vec3f place;
  int64_t count = 0;
  double floor = 0.0;
  int64_t other = 0;
  double value = 0.0;
};

/** A cell of the overlay's XY grid: the floors whose centroid lies in it. */
struct AasOverlayChunk
{
  vm::bbox3f bounds; // of its floors' vertices
  std::vector<uint32_t> floors;
};

/**
 * Phase 2C H3: a map primitive a cut source names (the core's Prim, overlay "aasvis 2"), as
 * the editor numbered it in the exported map: "// entity N", "// brush M" (a patch counts
 * as a brush), and its shape: the side count, the bounds and the vertex centroid as
 * written (the file's coordinates, before the AI's box), by which the editor finds it
 * when its number moved. A terrain primitive is the brush the compiler's terrain fold
 * made from the func_terrain numbered N.
 */
struct AasCutPrimitive
{
  enum class Type : uint8_t
  {
    Brush,
    Patch,
    Terrain,
  };
  Type type = Type::Brush;
  int32_t entity = -1;    // -1: an entity the map file does not hold (a layer patch's)
  int32_t primitive = -1; // -1: the entity itself (a terrain tile)
  int32_t sides = 0;      // the brush's sides as written (a terrain: the made brush's)
  vm::bbox3f bounds;
  // the mean of its distinct corners (a patch: of its control points; aasPointCentroid),
  // file coordinates; with the kind, side count and bounds it is the primitive's
  // identity (its number may move)
  vm::vec3f centroid;
};

/**
 * Phase 2C H3: what made a floor polygon edge (the core's Cut). The kind is the core's
 * (aasCutKindName, aasCutKindText); prim indexes AasOverlay::cutPrimitives (-1: none); side
 * is the brush side in the file's order (-1: none); the plane is the side as written when
 * sidePlane is set (a side, a midsplit, a gravity cut's floor: checked against the
 * editor's face), else the cut itself.
 */
struct AasCutSource
{
  uint8_t kind = 0;
  bool shared = false; // other primitives' sides lie on the same plane
  bool open = false;   // the cut runs on through open space past its source
  bool sidePlane = false;
  int32_t prim = -1;
  int32_t side = -1;
  vm::plane3f plane;
};

/** Phase 2C H3: a floor polygon edge a pick found (edge k runs from vertex k to k + 1). */
struct AasEdgePick
{
  uint32_t floor = 0;
  uint32_t edge = 0;
  uint32_t area = 0;
  vm::vec3f start;
  vm::vec3f end;
  float pixels = 0.0f;   // the edge's distance from the pick point on the screen
  float distance = 0.0f; // along the pick ray to the edge's nearest point
};

/**
 * Phase 2C H3: where to pick an edge. The view's projection (projection x view) and its
 * viewport size give the screen distance; the ray gives the pick point and the depth.
 */
struct AasEdgePickQuery
{
  vm::vec3f origin;
  vm::vec3f direction;
  vm::mat4x4f viewProjection;
  float viewportWidth = 1.0f;
  float viewportHeight = 1.0f;
  float maxPixels = 6.0f;
  // only edges nearer than this along the ray (the first brush the ray hits, so that the
  // edges behind a wall are not picked)
  float maxDistance = std::numeric_limits<float>::max();
  std::function<bool(uint32_t floor)> shown; // the floors the view draws; empty: every floor
};

/**
 * One AAS type's overlay as the editor shows it (Phase 2C K5): the <map>.<type>.aasvis
 * file rbdmap writes beside the compiled map, read through the shared core (AasVis.h),
 * kept in the compact form the AAS panel and its renderer read. No .aas is parsed in the
 * editor.
 */
class AasOverlay
{
public:
  static constexpr float ChunkSize = 4096.0f;

  std::filesystem::path path;
  std::string map;
  std::string type;
  uint32_t crc = 0;
  bool refused = false;
  std::string refusal; // K5 fix2: why the compiler refused it (the core's words); may be empty

  float stepHeight = 0.0f;
  float barrierHeight = 0.0f;
  float fallHeight = 0.0f;
  // Phase 2C H4: the type's bounding box (the settings line), by which the compiler expands
  // every AAS-solid brush
  vm::bbox3f box;

  std::vector<std::pair<std::string, std::string>> summary;

  std::vector<vm::vec3f> vertices;
  std::vector<uint32_t> floorVertexIndices;
  std::vector<AasOverlayArea> areas; // index = area number, [0] the dummy
  std::vector<AasOverlayFloor> floors;
  std::vector<std::pair<uint32_t, vm::bbox3f>> boxes; // non-floor areas (rbdmap only)

  std::vector<AasOverlayReach> reaches; // the non-walk, non-fly ones
  // the walk reaches as a CSR table by source area: area a's targets are
  // walkTargets[walkFirst[a] .. walkFirst[a + 1])
  std::vector<uint32_t> walkFirst;
  std::vector<uint32_t> walkTargets;

  std::vector<AasOverlaySeed> seeds;
  std::vector<AasOverlayProblem> problems;

  vm::bbox3f bounds; // of the floors
  std::vector<AasOverlayChunk> chunks;

  // Phase 2C H3: the cut sources ("aasvis 2"); an overlay of an older issue has none.
  // edgeSources runs beside floorVertexIndices: floor f's edge k (vertex k to k + 1) has
  // cutSources[edgeSources[f.first + k]]
  int formatVersion = 1;
  bool hasCutSources = false;
  std::vector<AasCutPrimitive> cutPrimitives;
  std::vector<AasCutSource> cutSources;
  std::vector<uint32_t> edgeSources;

  /** The value of a summary key, or nullopt. */
  std::optional<std::string_view> summaryValue(std::string_view key) const;

  /** The floor area whose floor polygon the ray hits first within maxDistance, or 0. */
  uint32_t pickFloorArea(
    const vm::vec3f& origin, const vm::vec3f& direction, float maxDistance) const;

  /**
   * Phase 2C H3: the shown floor edge nearest the pick point on the screen, within
   * maxPixels; of edges as near (within half a pixel), the one nearer along the ray, then
   * one of the floor the ray hits.
   */
  std::optional<AasEdgePick> pickFloorEdge(const AasEdgePickQuery& query) const;

  /** Phase 2C H3: the recorded source of a floor's edge, or null. */
  const AasCutSource* edgeSource(uint32_t floor, uint32_t edge) const;
  /** Phase 2C H3: the primitive a cut source names, or null. */
  const AasCutPrimitive* cutPrimitive(const AasCutSource& source) const;

  /** The bytes the compact form holds (vectors' capacities), for the cost gate. */
  size_t memoryBytes() const;
};

/**
 * The header lines of an overlay (the core's ReadOverlayHeader): enough for the type
 * list, the post-bake counter and the check against the .aas beside it.
 */
struct AasOverlayHeader
{
  std::filesystem::path path;
  std::string map;
  std::string type;
  uint32_t crc = 0;
  bool refused = false;
  std::string refusal; // K5 fix2: why the compiler refused it (the core's words); may be empty
  vm::bbox3f box;      // the type's bounding box
  float stepHeight = 0.0f;
  float barrierHeight = 0.0f;
  float fallHeight = 0.0f;
  uint64_t areas = 0;
  uint64_t clusters = 0;
  uint64_t portals = 0;
  // the byte size of the .aas the overlay was written beside; -1: not written (an overlay
  // from before core issue 5, or a refused type)
  int64_t aasBytes = -1;
  bool complete = false; // the file ends with its end line
};

/** One row of the post-bake counter: a type, or the total. */
struct AasTypeRam
{
  std::string type;
  uint64_t areas = 0;
  uint64_t bytes = 0;
  // why the type is not in the total (refused: the game loads nothing; stale: another
  // compile's overlay); empty: counted
  std::string excluded;
};

enum class AasOverlayLoadStatus
{
  Loaded,
  Incomplete, // no end line yet: rbdmap is still writing it
  Failed,
};

struct AasOverlayLoadResult
{
  AasOverlayLoadStatus status = AasOverlayLoadStatus::Failed;
  std::optional<AasOverlay> overlay;
  std::string error;
};

/**
 * The overlays of the given map in the given folder, <mapBaseName>.<type>.aasvis, sorted
 * by type name.
 */
std::vector<std::filesystem::path> findAasOverlays(
  const std::filesystem::path& directory, std::string_view mapBaseName);

/** The type of an overlay file from its name (<map>.<type>.aasvis), or empty. */
std::string aasOverlayType(const std::filesystem::path& path);

AasOverlayLoadResult loadAasOverlay(const std::filesystem::path& path);
AasOverlayLoadResult loadAasOverlay(std::string_view text, std::filesystem::path path);

/**
 * Reads the header lines through the core and checks the end line (the file's last
 * bytes); the sections are not read.
 */
Result<AasOverlayHeader> readAasOverlayHeader(const std::filesystem::path& path);

/**
 * Whether the overlay can belong to the .aas beside it (<map>.<type>, rbdmap writes
 * both): its crc is the map's geometry crc and proves nothing alone. When the overlay
 * names the .aas file's byte size, a different size is another compile's; this also
 * compares the file times, the .aas head (crc, type, bounding box, step, barrier and fall
 * heights) and its tail (the cluster and portal counts) without parsing the .aas. Empty:
 * nothing contradicts it; otherwise why the overlay is stale.
 */
std::string aasOverlayMismatch(const AasOverlayHeader& header);

/**
 * The post-bake counter through the core: one row a type (in the headers' order), then the
 * total. A refused type (no .aas: the game loads nothing) and a stale overlay (mismatch[i]
 * not empty: aasOverlayMismatch's answer for headers[i]; a shorter list = not stale) keep
 * their row with the reason in `excluded` and are not in the total.
 */
std::vector<AasTypeRam> aasPostBakeCounter(
  const std::vector<AasOverlayHeader>& headers,
  const std::vector<std::string>& mismatch = {});

/** The shared core's RAM estimate for an AAS type of the given number of areas. */
uint64_t estimateAasRamBytes(uint64_t areas);
/** R5's RAM budget the post-bake counter compares against. */
uint64_t aasRamBudgetBytes();
/** The share of the budget, in tenths of a percent (the core's rounding). */
uint64_t aasBudgetPermille(uint64_t bytes);

/** The change a problem of the given kind points to, one line. */
std::string_view aasProblemFix(std::string_view kind);

/**
 * How far back and up the 3D view stands to show a problem (K5 fix2, the core's rule the
 * game's aasVis goto shares): a component's size for its kinds, else 128 u.
 */
float aasProblemShowDistance(const AasOverlayProblem& problem);

/**
 * Phase 2C H3: the core's centroid of points (core issue 12, aasvis::PointCentroid): the
 * mean of the distinct points, a point within 0.1 u of an earlier one in every axis
 * counting once. The compiler records each primitive's so; the editor computes it the
 * same way to find the primitive by its shape.
 */
vm::vec3f aasPointCentroid(const std::vector<vm::vec3f>& points);

/** Phase 2C H3: the core's name of a cut kind ("side", "bevel", "grid" ...). */
std::string_view aasCutKindName(int32_t kind);

/** Phase 2C H3: what a cut of the given kind is and what the mapper can do about it. */
std::string_view aasCutKindText(int32_t kind);

} // namespace tb::mdl
